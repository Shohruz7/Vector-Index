"""Run one benchmark session on a c7i.2xlarge and a c7g.2xlarge (ADR 0014). Costs money.

    python3 bench/cloud.py run --grid sift1m-full --dataset sift1m [--dry-run]
    python3 bench/cloud.py collect <run-id>    # reconnect: wait, download, destroy

Needs the `aws` CLI with credentials, `uv`, and `npm ci` done in infra/. Standard library only.
The machines terminate themselves, after uploading or at the time cap, so losing this process or
the laptop never leaves them running. docs/runbooks/cloud-bench.md has the first-time setup.

Exit codes: 0 ok · 1 a run failed or a result is invalid · 2 a check failed, nothing created ·
3 drift flagged (files kept) · 4 lost contact, use `collect` · 5 teardown failed.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import signal
import subprocess
import sys
import tempfile
import time
from collections.abc import Callable
from datetime import UTC, datetime
from pathlib import Path

import schema

REPO = Path(__file__).resolve().parent.parent
REGION = "us-east-2"
# (stack output with the instance id, instance type, on-demand USD per hour). Prices: us-east-2,
# Linux, from AWS's price list on 2026-12-26.
MACHINES = (("X86InstanceId", "c7i.2xlarge", 0.357), ("ArmInstanceId", "c7g.2xlarge", 0.289))
# Not grids: the machines run these scripts (int8 and build scaling; the HTTP server).
JOBS = {"extras": "extras.py", "server": "server.py"}
ARCHIVES = {"siftsmall": ("siftsmall.tar.gz",), "sift1m": ("siftsmall.tar.gz", "sift.tar.gz")}
VCPU_QUOTA_CODE = "L-1216C47A"  # Running on-demand standard instances
VCPUS_NEEDED = 16
MAX_FAILED_POLLS = 10
POLL_SECONDS = 60
RESULT_NAME = re.compile(r"^(sweep|extras|server)-[A-Za-z0-9._-]+\.json$")
STUCK_MARKER = "result not uploaded"  # printed by infra/scripts/run-bench.sh


class CheckError(Exception):
    """A check before the run failed; nothing was created."""


class LostContact(Exception):
    """AWS can't be reached; the machines are left to stop themselves."""


class RunFailed(Exception):
    """The session cannot go on; tear down."""


def run_command(
    cmd: list[str], *, cwd: Path = REPO, capture: bool = True, own_session: bool = False
) -> subprocess.CompletedProcess:
    try:
        return subprocess.run(
            cmd,
            cwd=cwd,
            capture_output=capture,
            text=True,
            check=False,
            start_new_session=own_session,
        )
    except OSError as e:
        return subprocess.CompletedProcess(cmd, 127, "", str(e))


Runner = Callable[..., subprocess.CompletedProcess]


def published_name(name: str, instance_type: str) -> str:
    """Both machines write the same file name, so the instance type goes in before the date."""
    new, n = re.subn(r"-(\d{8}-(?:[0-9a-f]{7}|unknown))", rf"-{instance_type}-\1", name)
    if n != 1:
        raise RunFailed(f"unexpected results file name: {name}")
    return new


def publish(source: Path, results_dir: Path, instance_type: str) -> Path:
    """Copies the bytes unchanged; never overwrites (-r2, ...), and skips an identical file."""
    data = source.read_bytes()
    first = results_dir / published_name(source.name, instance_type)
    target, n = first, 2
    while target.exists():
        if target.read_bytes() == data:
            return target
        target = first.with_name(f"{first.stem}-r{n}{first.suffix}")
        n += 1
    results_dir.mkdir(parents=True, exist_ok=True)
    target.write_bytes(data)
    return target


def check_result(path: Path, commit: str, instance_type: str) -> dict:
    """The downloaded session file, or RunFailed saying why it can't be used."""
    try:
        doc = json.loads(path.read_text())
        schema.validate(doc)
        found = (
            doc["env"]["git_commit"],
            doc["env"]["git_dirty"],
            doc["host"]["cloud"]["instance_type"],
        )
    except (OSError, ValueError, KeyError, TypeError) as e:
        raise RunFailed(f"{path.name}: not a valid results file: {e}") from e
    if found[0] != commit:
        raise RunFailed(f"{path.name}: measured commit {found[0]}, expected {commit}")
    if found[1] is not False:
        raise RunFailed(f"{path.name}: git_dirty is {found[1]!r}, so the session is not citable")
    if found[2] != instance_type:
        raise RunFailed(f"{path.name}: ran on {found[2]}, expected {instance_type}")
    return doc


class Cloud:
    def __init__(
        self,
        *,
        repo: Path = REPO,
        runner: Runner = run_command,
        sleep: Callable[[float], None] = time.sleep,
        ask: Callable[[str], str] = input,
        log: Callable[[str], None] = print,
    ) -> None:
        self.repo, self.runner, self.sleep, self.ask, self.log = repo, runner, sleep, ask, log
        self.work = repo / "bench/work/cloud"
        self.results = repo / "bench/results"
        self.failed_polls = 0
        self.as_operator: list[str] = []

    # ---- commands ----

    def aws(self, *args: str) -> subprocess.CompletedProcess:
        prefix = self.as_operator if args[0] == "ssm" else []
        return self.runner([*prefix, "aws", *args, "--region", REGION], cwd=self.repo)

    def use_operator(self, role_arn: str) -> None:
        """Makes SSM calls as the stack's role, named in a private copy of the AWS config: AWS
        refuses commands sent with an `aws login` session itself (ADR 0014, amendment 3)."""
        own = Path(os.environ.get("AWS_CONFIG_FILE", Path.home() / ".aws/config"))
        source = os.environ.get("AWS_PROFILE", "default")
        config = Path(tempfile.mkdtemp(prefix="vindex-aws-")) / "config"
        config.write_text(
            (own.read_text() if own.exists() else "")
            + f"\n[profile vindex-operator]\nrole_arn = {role_arn}\nsource_profile = {source}\n"
        )
        self.as_operator = ["env", f"AWS_CONFIG_FILE={config}", "AWS_PROFILE=vindex-operator"]

    def must(self, done: subprocess.CompletedProcess, what: str, error=CheckError) -> str:
        if done.returncode != 0:
            raise error(f"{what} failed: {(done.stderr or '').strip()}")
        return (done.stdout or "").strip()

    def aws_json(self, *args: str, what: str, error=CheckError) -> object:
        return json.loads(self.must(self.aws(*args, "--output", "json"), what, error) or "null")

    def poll(self, *args: str, absent: tuple[str, ...] = ()) -> str | None:
        """An AWS call made while waiting. None when it says the thing is not there; retries
        other failures, and gives up with LostContact."""
        while True:
            done = self.aws(*args)
            if done.returncode == 0:
                self.failed_polls = 0
                return (done.stdout or "").strip()
            error = (done.stderr or "").strip()
            if any(text in error for text in absent):
                self.failed_polls = 0
                return None
            self.failed_polls += 1
            if "expired" in error.lower() or self.failed_polls >= MAX_FAILED_POLLS:
                raise LostContact(error)
            self.sleep(POLL_SECONDS)

    def stack_outputs(self, name: str, error=CheckError) -> dict[str, str] | None:
        """A stack's outputs, or None when there is no such stack."""
        done = self.aws("cloudformation", "describe-stacks", "--stack-name", name)
        if done.returncode != 0:
            if "does not exist" in (done.stderr or ""):
                return None
            raise error(f"describe-stacks {name} failed: {(done.stderr or '').strip()}")
        stack = json.loads(done.stdout)["Stacks"][0]
        return {o["OutputKey"]: o["OutputValue"] for o in stack.get("Outputs", [])}

    # ---- checks ----

    def check_local(self, grid: str, dataset: str) -> str:
        """Everything that can be checked without AWS. Returns the commit to measure."""
        if not re.fullmatch(r"[a-z0-9-]+", grid):
            raise CheckError(f"grid: a name such as sift1m-full, got {grid!r}")
        if grid not in JOBS:
            validate = "import json, sys, sweep; sweep.validate_grid(json.load(open(sys.argv[1])))"
            self.must(
                self.runner(
                    ["uv", "run", "python", "-c", validate, f"grids/{grid}.json"],
                    cwd=self.repo / "bench",
                ),
                f"grid {grid}",
            )
        git = lambda *a: self.must(self.runner(["git", *a], cwd=self.repo), f"git {a[0]}")
        if git("status", "--porcelain", "--untracked-files=no"):
            raise CheckError("the tree has uncommitted changes")
        commit = git("rev-parse", "HEAD")
        # An untracked file passes `status` above but is missing from the machines' clone.
        git(
            "cat-file",
            "-e",
            f"HEAD:bench/{JOBS.get(grid, f'grids/{grid}.json')}",
        )
        git("fetch", "--quiet", "origin")
        if not git("branch", "-r", "--contains", commit):
            raise CheckError(f"commit {commit[:7]} is not on GitHub: push it first")
        pinned = dict(
            reversed(line.split())
            for line in (self.repo / "scripts/checksums.txt").read_text().splitlines()
            if line.strip()
        )
        for name in ARCHIVES[dataset]:
            path = self.repo / "data/downloads" / name
            if not path.is_file():
                raise CheckError(f"{path} is missing: run `make data`")
            with path.open("rb") as f:
                if hashlib.file_digest(f, "sha256").hexdigest() != pinned.get(name):
                    raise CheckError(f"{path} does not match scripts/checksums.txt")
        if not (self.repo / "infra/node_modules/.bin/cdk").exists():
            raise CheckError("run `npm ci` in infra/ first")
        return commit

    def check_aws(self) -> tuple[str, str]:
        """Read-only AWS checks. Returns (bucket, availability zone)."""
        self.must(self.aws("sts", "get-caller-identity"), "AWS credentials")
        base = self.stack_outputs("BenchBaseStack")
        if not base or "BucketName" not in base:
            raise CheckError("BenchBaseStack is not deployed: see the runbook (make bench-base)")
        if self.stack_outputs("BenchStack") is not None:
            raise CheckError("a BenchStack already exists: `collect` its run, or make bench-down")
        quota = self.aws_json(
            "service-quotas", "get-service-quota", "--service-code", "ec2",
            "--quota-code", VCPU_QUOTA_CODE, what="reading the vCPU quota",
        )["Quota"]["Value"]  # fmt: skip
        if quota < VCPUS_NEEDED:
            raise CheckError(f"the on-demand vCPU quota is {quota:g}, {VCPUS_NEEDED} are needed")
        types = [t for _, t, _ in MACHINES]
        offered = self.aws_json(
            "ec2", "describe-instance-type-offerings", "--location-type", "availability-zone",
            "--filters", f"Name=instance-type,Values={','.join(types)}",
            what="reading instance type offerings",
        )["InstanceTypeOfferings"]  # fmt: skip
        zones: dict[str, set[str]] = {}
        for o in offered:
            zones.setdefault(o["Location"], set()).add(o["InstanceType"])
        both = sorted(z for z, found in zones.items() if found >= set(types))
        if not both:
            raise CheckError(f"no availability zone in {REGION} offers both {types}")
        return base["BucketName"], both[0]

    # ---- state ----

    def state_path(self, run_id: str) -> Path:
        return self.work / f"{run_id}.json"

    def save(self, state: dict) -> None:
        self.work.mkdir(parents=True, exist_ok=True)
        self.state_path(state["run_id"]).write_text(json.dumps(state, indent=2) + "\n")

    # ---- run ----

    def plan(self, commit: str, grid: str, dataset: str, max_hours: int) -> str:
        rate = sum(price for _, _, price in MACHINES)
        return (
            f"commit {commit[:7]}, grid {grid}, dataset {dataset}, region {REGION}\n"
            f"machines: {', '.join(t for _, t, _ in MACHINES)}; each terminates after "
            f"{max_hours} h at the latest\n"
            f"highest compute cost: ${rate * max_hours:.2f} (${rate:.3f}/h for both; "
            "disks, addresses and storage add a little)"
        )

    def run(self, grid: str, dataset: str, max_hours: int = 14, dry_run: bool = False) -> int:
        if not 1 <= max_hours <= 47:
            raise CheckError("--max-hours must be from 1 to 47")
        commit = self.check_local(grid, dataset)
        if dry_run:
            self.log(self.plan(commit, grid, dataset, max_hours))
            self.log("dry run: local checks passed; no AWS call was made")
            return 0
        bucket, az = self.check_aws()
        self.log(self.plan(commit, grid, dataset, max_hours))
        if self.ask("This costs money. Type yes to start: ").strip() != "yes":
            self.log("not started")
            return 2
        for name in ARCHIVES[dataset]:
            local = self.repo / "data/downloads" / name
            with local.open("rb") as f:
                digest = hashlib.file_digest(f, "sha256").hexdigest()
            found = self.aws(
                "s3api", "head-object", "--bucket", bucket, "--key", f"datasets/{name}",
                "--query", "Metadata.sha256", "--output", "text",
            )  # fmt: skip
            if found.returncode != 0 or (found.stdout or "").strip() != digest:
                self.log(f"uploading {name}")
                copy = self.aws(
                    "s3", "cp", "--only-show-errors", "--metadata", f"sha256={digest}",
                    str(local), f"s3://{bucket}/datasets/{name}",
                )  # fmt: skip
                self.must(copy, f"uploading {name}")
        stamp = datetime.now(UTC).strftime("%Y%m%d-%H%M%S")
        state = {
            "run_id": f"{stamp}-{commit[:7]}",
            "commit": commit,
            "bucket": bucket,
            "grid": grid,
            "dataset": dataset,
            "machines": {},
        }
        self.save(state)  # before anything exists, so `collect` can always clean up
        self.log(f"run id {state['run_id']}")

        def body() -> None:
            self.deploy(state, az, max_hours)
            self.start(state)

        return self.finish_run(state, body)

    def deploy(self, state: dict, az: str, max_hours: int) -> None:
        outputs = self.work / f"{state['run_id']}-outputs.json"
        done = self.runner(
            ["npx", "cdk", "deploy", "BenchStack", "--exclusively", "--require-approval", "never",
             "-c", f"az={az}", "-c", f"maxHours={max_hours}", "--outputs-file", str(outputs)],
            cwd=self.repo / "infra",
            capture=False,
        )  # fmt: skip
        if done.returncode != 0:
            raise RunFailed("cdk deploy failed")
        values = json.loads(outputs.read_text())["BenchStack"]
        state["document"] = values["DocumentName"]
        state["machines"] = {t: {"instance": values[key]} for key, t, _ in MACHINES}
        state["operator"] = values["OperatorRoleArn"]
        self.save(state)
        self.use_operator(state["operator"])

    def start(self, state: dict) -> None:
        ids = [m["instance"] for m in state["machines"].values()]
        self.log("waiting for both machines to register with SSM")
        for _ in range(40):
            online = self.poll(
                "ssm", "describe-instance-information",
                "--filters", f"Key=InstanceIds,Values={','.join(ids)}",
                "--query", "InstanceInformationList[?PingStatus=='Online'].InstanceId",
                "--output", "text",
            )  # fmt: skip
            if set(online.split()) >= set(ids):
                break
            self.sleep(15)
        else:
            raise RunFailed("the machines did not register with SSM in 10 minutes")
        for label, machine in state["machines"].items():
            parameters = {
                "commit": [state["commit"]],
                "dataset": [state["dataset"]],
                "grid": [state["grid"]],
                "runId": [state["run_id"]],
                "label": [label],
            }
            sent = self.aws_json(
                "ssm", "send-command", "--document-name", state["document"],
                "--instance-ids", machine["instance"], "--parameters", json.dumps(parameters),
                what=f"starting the run on {label}", error=RunFailed,
            )  # fmt: skip
            machine["command"] = sent["Command"]["CommandId"]
            self.save(state)
            self.log(f"started on {label}")

    # ---- wait, collect, teardown ----

    def status_of(self, state: dict, label: str) -> dict | None:
        key = f"results/{state['run_id']}/{label}/status.json"
        url = f"s3://{state['bucket']}/{key}"
        text = self.poll("s3", "cp", "--only-show-errors", url, "-", absent=("(404)",))
        return None if text is None else json.loads(text)

    def outcome(self, state: dict, label: str) -> str | None:
        """None while the machine is working; "finished", "failed", or "stuck" (it holds the
        only copy of a result, so it must not be destroyed)."""
        machine = state["machines"][label]
        status = self.status_of(state, label)
        if status is not None:
            return "stuck" if status.get("kept") else "finished"
        if "command" not in machine:
            return "failed"
        instance = self.poll(
            "ec2", "describe-instances", "--instance-ids", machine["instance"],
            "--query", "Reservations[0].Instances[0].State.Name", "--output", "text",
            absent=("InvalidInstanceID.NotFound",),
        )  # fmt: skip
        if instance in (None, "None", "shutting-down", "terminated", "stopping", "stopped"):
            # It may have uploaded between the two calls.
            return "finished" if self.status_of(state, label) is not None else "failed"
        invocation = self.poll(
            "ssm", "get-command-invocation", "--command-id", machine["command"],
            "--instance-id", machine["instance"], "--output", "json",
            absent=("InvocationDoesNotExist",),
        )  # fmt: skip
        if invocation is None:
            return None
        invocation = json.loads(invocation)
        if invocation["Status"] in ("Pending", "InProgress", "Delayed", "Cancelling"):
            return None
        if self.status_of(state, label) is not None:
            return None  # read it on the next round
        if STUCK_MARKER in invocation.get("StandardOutputContent", ""):
            return "stuck"
        return "failed"

    def save_ssm_output(self, state: dict, label: str) -> None:
        """What the command printed. When the machine could not install `aws`, this is the only
        log there is."""
        machine = state["machines"][label]
        if "command" not in machine:
            return
        done = self.aws(
            "ssm", "get-command-invocation", "--command-id", machine["command"],
            "--instance-id", machine["instance"], "--output", "json",
        )  # fmt: skip
        if done.returncode != 0:
            return
        found = json.loads(done.stdout)
        # A command AWS refuses prints nothing: only this says AccessDenied.
        self.log(f"{label}: the command ended with {found.get('StatusDetails')}")
        path = self.work / state["run_id"] / label / "ssm.log"
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(
            found.get("StandardOutputContent", "") + found.get("StandardErrorContent", "")
        )
        self.log(f"{label}: command output in {path}")

    def wait(self, state: dict) -> None:
        done: set[str] = set()
        while True:
            for label, machine in state["machines"].items():
                if label in done or not (found := self.outcome(state, label)):
                    continue
                done.add(label)
                self.log(f"{label}: {found}")
                if found == "stuck":
                    # Recorded now: Ctrl-C or an error later must not destroy it.
                    machine["stuck"] = True
                    self.save(state)
                    self.log(
                        f"{label} could not upload its result and stays up until the time cap. "
                        "Fetch /opt/bench/out through SSM (see the runbook), then run "
                        "`make bench-down`."
                    )
                if found != "finished":
                    self.save_ssm_output(state, label)
            if len(done) == len(state["machines"]):
                return
            self.sleep(POLL_SECONDS)

    def collect_files(self, state: dict) -> int:
        """Downloads everything and publishes the valid results. Returns the exit code."""
        code = 0
        for label in state["machines"]:
            local = self.work / state["run_id"] / label
            local.mkdir(parents=True, exist_ok=True)
            prefix = f"s3://{state['bucket']}/results/{state['run_id']}/{label}/"
            self.poll("s3", "cp", "--only-show-errors", "--recursive", prefix, str(local))
            try:
                status_file = local / "status.json"
                if not status_file.exists():
                    raise RunFailed("no status.json: the run did not finish")
                status = json.loads(status_file.read_text())
                name = status.get("result")
                if status.get("exit_code") not in (0, 3) or not name:
                    ended = status.get("exit_code")
                    hint = " (stopped before the time cap)" if ended == 124 else ""
                    raise RunFailed(f"the run ended with exit code {ended}{hint}")
                if not RESULT_NAME.match(name):
                    raise RunFailed(f"unexpected results file name: {name!r}")
                doc = check_result(local / name, state["commit"], label)
                target = publish(local / name, self.results, label)
                self.log(f"{label}: {target}")
                if doc.get("session", doc)["drift"]["flagged"]:  # jobs have it at the top
                    self.log(f"{label}: DRIFT FLAGGED, the session is not citable: rerun it")
                    code = code or 3
            except RunFailed as e:
                self.log(f"{label}: {e} (logs, if any, in {local})")
                code = 1
        return code

    def destroy(self) -> bool:
        """Removes BenchStack and confirms it is gone. A second Ctrl-C does not interrupt it."""
        self.log("destroying BenchStack")
        previous = signal.signal(signal.SIGINT, signal.SIG_IGN)
        try:
            self.runner(
                ["npx", "cdk", "destroy", "BenchStack", "--exclusively", "--force"],
                cwd=self.repo / "infra",
                capture=False,
                own_session=True,
            )
            try:
                if self.stack_outputs("BenchStack", error=RunFailed) is None:
                    return True
            except RunFailed as e:
                self.log(str(e))
            running = self.aws(
                "ec2", "describe-instances", "--filters", "Name=tag:project,Values=Vector-Index",
                "Name=instance-state-name,Values=pending,running,stopping,stopped",
                "--query", "Reservations[].Instances[].InstanceId", "--output", "text",
            )  # fmt: skip
            left = (running.stdout or "").strip() if running.returncode == 0 else "unknown"
            self.log(
                "TEARDOWN FAILED: BenchStack still exists or could not be checked. "
                f"Instances still up: {left or 'none'}. Remove it with `make bench-down` and "
                "check the EC2 console."
            )
            return False
        finally:
            signal.signal(signal.SIGINT, previous)

    def finish_run(self, state: dict, before_wait: Callable[[], None]) -> int:
        """before_wait, then wait and collect; tears down however that ends, except when the
        machines must be left alone."""
        run_id = state["run_id"]
        teardown, code = True, 1
        try:
            before_wait()
            self.wait(state)
            code = self.collect_files(state)
        except LostContact as e:
            code = 4
            # With no command sent, nothing on the machines will shut them down before the cap.
            teardown = not any("command" in m for m in state["machines"].values())
            then = "Trying to tear down." if teardown else "The machines stop themselves."
            self.log(
                f"lost contact with AWS: {e}\n{then} Later, run:\n"
                f"  python3 bench/cloud.py collect {run_id}"
            )
        except RunFailed as e:
            self.log(str(e))
        except KeyboardInterrupt:
            self.log(
                "interrupted. Results already uploaded can still be fetched with "
                f"`python3 bench/cloud.py collect {run_id}`."
            )
        finally:
            # In `finally` so that an unexpected error tears down too.
            kept = [label for label, m in state["machines"].items() if m.get("stuck")]
            if kept:
                teardown, code = False, max(code, 1)
                self.log(f"BenchStack is left up for {', '.join(kept)}")
            torn_down = self.destroy() if teardown else True
        return code if torn_down else 5

    def collect(self, run_id: str) -> int:
        path = self.state_path(run_id)
        if not path.is_file():
            raise CheckError(f"no such run: {path} not found")
        state = json.loads(path.read_text())
        if "operator" in state:
            self.use_operator(state["operator"])
        live = self.stack_outputs("BenchStack")
        ours = {m["instance"] for m in state["machines"].values()}
        theirs = {live[key] for key, _, _ in MACHINES if key in live} if live else set()
        if live is None or not ours or theirs != ours:
            # Only download: the machines are gone, or the stack is not provably this run's.
            if live is not None:
                self.log(
                    "a BenchStack exists that this run cannot claim; it is left alone. If no "
                    "other run is using it, remove it with `make bench-down`."
                )
            if not ours:
                state["machines"] = {t: {} for _, t, _ in MACHINES}
            try:
                return self.collect_files(state)
            except LostContact as e:
                self.log(f"lost contact with AWS: {e}")
                return 4
        return self.finish_run(state, lambda: None)


def main(argv: list[str] | None = None, cloud: Cloud | None = None) -> int:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawTextHelpFormatter)
    sub = p.add_subparsers(dest="command", required=True)
    run = sub.add_parser("run")
    run.add_argument(
        "--grid",
        required=True,
        help="a name in bench/grids/, without .json, or extras or server (bench/<name>.py)",
    )
    run.add_argument("--dataset", required=True, choices=sorted(ARCHIVES))
    run.add_argument("--max-hours", type=int, default=14)
    run.add_argument("--dry-run", action="store_true", help="local checks and the plan only")
    collect = sub.add_parser("collect")
    collect.add_argument("run_id")
    a = p.parse_args(argv)
    cloud = cloud or Cloud()
    try:
        if a.command == "collect":
            return cloud.collect(a.run_id)
        return cloud.run(a.grid, a.dataset, a.max_hours, a.dry_run)
    except CheckError as e:
        print(f"cloud.py: {e}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
