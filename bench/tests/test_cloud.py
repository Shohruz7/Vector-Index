"""bench/cloud.py against a fake of aws, cdk, git and uv. No command leaves this process."""

from __future__ import annotations

import hashlib
import json
import subprocess
from pathlib import Path

import pytest
import test_schema

import cloud

COMMIT = "a" * 40
X86, ARM = "c7i.2xlarge", "c7g.2xlarge"
OPERATOR = "arn:aws:iam::000000000000:role/operator"
NAME = "sweep-siftsmall-siftsmall-smoke-20270105-aaaaaaa.json"
# A real session file from this repo, relabelled per test as a cloud run.
TEMPLATE = json.loads(
    (cloud.REPO / "bench/results/sweep-sift1m-sift1m-full-20261210-bb0dddc.json").read_text()
)


def session(instance_type: str, *, drift: bool = False, dirty: bool = False) -> str:
    doc = json.loads(json.dumps(TEMPLATE))
    doc["env"]["git_commit"] = COMMIT
    doc["env"]["git_dirty"] = dirty
    doc["host"]["cloud"] = {
        "provider": "aws",
        "instance_type": instance_type,
        "region": "us-east-2",
        "availability_zone": "us-east-2a",
        "ami_id": "ami-test",
    }
    doc["session"]["drift"]["flagged"] = drift
    return json.dumps(doc)


def extras(instance_type: str, *, drift: bool = False) -> str:
    source = json.loads(session(instance_type, drift=drift))
    doc = test_schema.extras() | {k: source[k] for k in ("env", "host")}
    doc["drift"] = source["session"]["drift"]
    for run in doc["runs"]:
        run["env"] |= {k: doc["env"][k] for k in ("git_commit", "git_dirty")}
    return json.dumps(doc)


def server(instance_type: str) -> str:
    source = json.loads(session(instance_type))
    doc = test_schema.server() | {k: source[k] for k in ("env", "host")}
    return json.dumps(doc)


def option(cmd: list[str], flag: str) -> str:
    return cmd[cmd.index(flag) + 1]


class Fake:
    """`machines` says how each one ends: ok, fail, drift, dirty, invalid, badname, gone (it
    terminates without a word), kept (result stuck, status says so), silent-stuck (result and
    status stuck, only the SSM output says so), or busy (still running)."""

    def __init__(self) -> None:
        self.calls: list[list[str]] = []
        self.s3: dict[str, str] = {}
        self.stack: dict[str, str] | None = None
        self.base: dict[str, str] | None = {"BucketName": "bucket"}
        self.machines = {X86: "ok", ARM: "ok"}
        self.git = {"status": "", "rev-parse": COMMIT, "fetch": "", "branch": "origin/x"}
        self.quota = 32.0
        self.zones = ["us-east-2b", "us-east-2a"]
        self.grid_ok = True
        self.grid_committed = True
        self.digests: dict[str, str] = {}
        self.credentials_ok = True
        self.deploy_ok = True
        self.destroy_ok = True
        self.poll_errors: list[str] = []  # stderr for the next polls, then they work again
        self.errors_after_start: list[str] = []  # the same, once both machines are started
        self.started = 0
        self.as_operator = False  # whether the current call runs as the stack's role

    def ran(self, *words: str) -> bool:
        return any(all(w in c for w in words) for c in self.calls)

    def __call__(self, cmd, *, cwd=None, capture=True, own_session=False):
        self.calls.append(cmd)
        code, out, err = getattr(self, f"_{cmd[0]}")(cmd)
        return subprocess.CompletedProcess(cmd, code, out, err)

    def _env(self, cmd):
        """env AWS_CONFIG_FILE=... AWS_PROFILE=... aws ..."""
        config = Path(cmd[1].removeprefix("AWS_CONFIG_FILE=")).read_text()
        profile = cmd[2].removeprefix("AWS_PROFILE=")
        assert f"[profile {profile}]\nrole_arn = {OPERATOR}\nsource_profile = " in config
        self.as_operator = True
        try:
            return self._aws(cmd[3:])
        finally:
            self.as_operator = False

    def _uv(self, cmd):
        return (0, "", "") if self.grid_ok else (1, "", "grid: missing 'k'")

    def _git(self, cmd):
        if cmd[1] == "cat-file":
            return (0, "", "") if self.grid_committed else (128, "", "not in HEAD")
        return 0, self.git[cmd[1]], ""

    def _npx(self, cmd):
        if "deploy" in cmd:
            if not self.deploy_ok:
                self.stack = {}
                return 1, "", "CREATE_FAILED"
            self.stack = {
                "X86InstanceId": "i-x86",
                "ArmInstanceId": "i-arm",
                "DocumentName": "d",
                "OperatorRoleArn": OPERATOR,
            }
            Path(option(cmd, "--outputs-file")).write_text(json.dumps({"BenchStack": self.stack}))
        elif self.destroy_ok:
            self.stack = None
        else:
            return 1, "", "DELETE_FAILED"
        return 0, "", ""

    def _aws(self, cmd):
        service, action = cmd[1], cmd[2]
        # Only the calls made while waiting: SSM, and reads from the bucket.
        paths = [a for a in cmd[3:-2] if not a.startswith("--")]
        downloading = (service, action) == ("s3", "cp") and paths[0].startswith("s3://")
        polling = service == "ssm" or downloading
        if polling and self.poll_errors:
            return 255, "", self.poll_errors.pop(0)
        if (service, action) == ("sts", "get-caller-identity"):
            return (0, "{}", "") if self.credentials_ok else (255, "", "ExpiredToken")
        if service == "cloudformation":
            name = option(cmd, "--stack-name")
            outputs = self.base if name == "BenchBaseStack" else self.stack
            if outputs is None:
                return 255, "", f"Stack with id {name} does not exist"
            listed = [{"OutputKey": k, "OutputValue": v} for k, v in outputs.items()]
            return 0, json.dumps({"Stacks": [{"Outputs": listed}]}), ""
        if service == "service-quotas":
            return 0, json.dumps({"Quota": {"Value": self.quota}}), ""
        if action == "describe-instance-type-offerings":
            offered = [{"Location": z, "InstanceType": t} for z in self.zones for t in (X86, ARM)]
            return 0, json.dumps({"InstanceTypeOfferings": offered}), ""
        if action == "head-object":
            url = f"s3://bucket/{option(cmd, '--key')}"
            if url not in self.s3:
                return 255, "", "An error occurred (404): Not Found"
            return 0, self.digests.get(url, "None"), ""
        if service == "s3":
            return self._copy(cmd)
        if action == "describe-instance-information":
            return 0, "i-x86\ti-arm", ""
        if action == "send-command" and not self.as_operator:
            # What AWS does with an `aws login` session: it takes the command, then refuses it.
            label = X86 if option(cmd, "--instance-ids") == "i-x86" else ARM
            self.machines[label] = "denied"
            return 0, json.dumps({"Command": {"CommandId": f"cmd-{label}"}}), ""
        if action == "send-command":
            return self._start(json.loads(option(cmd, "--parameters")))
        if action == "describe-instances":
            if "--instance-ids" not in cmd:
                return 0, "i-arm", ""  # the tag query after a failed teardown
            label = X86 if option(cmd, "--instance-ids") == "i-x86" else ARM
            return 0, "terminated" if self.machines[label] == "gone" else "running", ""
        assert action == "get-command-invocation"
        label = X86 if option(cmd, "--instance-id") == "i-x86" else ARM
        ending = self.machines[label]
        status = "InProgress" if ending == "busy" else "Failed"
        output = "result not uploaded; it stays in ..." if ending == "silent-stuck" else ""
        details = "AccessDenied" if ending == "denied" else status
        found = {"Status": status, "StatusDetails": details, "StandardOutputContent": output}
        return 0, json.dumps(found), ""

    def _copy(self, cmd):
        args = cmd[3:]
        if "--metadata" in args:
            del args[args.index("--metadata") : args.index("--metadata") + 2]
        source, target = [a for a in args if not a.startswith("--")][:2]
        if "--recursive" in cmd:
            for url, body in self.s3.items():
                if url.startswith(source):
                    (Path(target) / url.removeprefix(source)).write_text(body)
        elif source.startswith("s3://"):
            if source not in self.s3:
                return 1, "", "fatal error: An error occurred (404): Key does not exist"
            return 0, self.s3[source], ""
        else:
            self.s3[target] = "archive"
            self.digests[target] = option(cmd, "--metadata").removeprefix("sha256=")
        return 0, "", ""

    def _start(self, parameters):
        label, run_id = parameters["label"][0], parameters["runId"][0]
        ending = self.machines[label]
        prefix = f"s3://bucket/results/{run_id}/{label}/"
        if ending not in ("gone", "busy", "silent-stuck"):
            status = {"exit_code": 0, "result": NAME, "kept": False}
            if parameters.get("grid") == ["server"]:
                status["result"] = "server-siftsmall-20270105-aaaaaaa.json"
                self.s3[prefix + status["result"]] = server(label)
                self.s3[prefix + "status.json"] = json.dumps(status)
                return 0, json.dumps({"Command": {"CommandId": f"cmd-{label}"}}), ""
            if parameters.get("grid") == ["extras"]:
                status["result"] = "extras-siftsmall-20270105-aaaaaaa.json"
                self.s3[prefix + status["result"]] = extras(label, drift=ending == "drift")
                status["exit_code"] = 3 if ending == "drift" else 0
                self.s3[prefix + "status.json"] = json.dumps(status)
                return 0, json.dumps({"Command": {"CommandId": f"cmd-{label}"}}), ""
            if ending in ("fail", "kept"):
                status = {"exit_code": 1, "result": None, "kept": ending == "kept"}
            elif ending == "badname":
                status["result"] = "../../escape.json"
            else:
                body = session(label, drift=ending == "drift", dirty=ending == "dirty")
                self.s3[prefix + NAME] = "{}" if ending == "invalid" else body
                status["exit_code"] = 3 if ending == "drift" else 0
            self.s3[prefix + "status.json"] = json.dumps(status)
        self.started += 1
        if self.started == 2:
            self.poll_errors += self.errors_after_start
        return 0, json.dumps({"Command": {"CommandId": f"cmd-{label}"}}), ""


@pytest.fixture
def repo(tmp_path: Path) -> Path:
    downloads = tmp_path / "data/downloads"
    downloads.mkdir(parents=True)
    lines = []
    for name in ("siftsmall.tar.gz", "sift.tar.gz"):
        (downloads / name).write_text(name)
        lines.append(f"{hashlib.sha256(name.encode()).hexdigest()}  {name}")
    (tmp_path / "scripts").mkdir()
    (tmp_path / "scripts/checksums.txt").write_text("\n".join(lines) + "\n")
    (tmp_path / "infra/node_modules/.bin").mkdir(parents=True)
    (tmp_path / "infra/node_modules/.bin/cdk").write_text("")
    return tmp_path


class Harness:
    def __init__(self, repo: Path) -> None:
        self.fake = Fake()
        self.messages: list[str] = []
        self.answer = "yes"
        self.sleeps = 0
        self.interrupt_on_sleep = False
        self.repo = repo
        self.cloud = cloud.Cloud(
            repo=repo,
            runner=self.fake,
            sleep=self.sleep,
            ask=lambda _: self.answer,
            log=self.messages.append,
        )

    def sleep(self, _: float) -> None:
        self.sleeps += 1
        assert self.sleeps < 200, "waiting forever"
        if self.interrupt_on_sleep:
            raise KeyboardInterrupt

    def run(self, *extra: str) -> int:
        argv = ["run", "--grid", "siftsmall-smoke", "--dataset", "siftsmall", *extra]
        return cloud.main(argv, self.cloud)

    def published(self) -> list[str]:
        return sorted(p.name for p in (self.repo / "bench/results").glob("*.json"))

    def destroyed(self) -> bool:
        return self.fake.ran("cdk", "destroy")

    def run_id(self) -> str:
        [state] = [
            p
            for p in (self.repo / "bench/work/cloud").glob("*.json")
            if not p.name.endswith("-outputs.json")
        ]
        return state.stem

    def said(self, text: str) -> bool:
        return any(text in m for m in self.messages)


@pytest.fixture
def h(repo: Path) -> Harness:
    return Harness(repo)


BOTH = [
    f"sweep-siftsmall-siftsmall-smoke-{ARM}-20270105-aaaaaaa.json",
    f"sweep-siftsmall-siftsmall-smoke-{X86}-20270105-aaaaaaa.json",
]


def test_success_publishes_both_files_unchanged_and_destroys(h: Harness) -> None:
    assert h.run() == 0
    assert h.published() == BOTH
    for name, label in zip(BOTH, (ARM, X86), strict=True):
        assert (h.repo / "bench/results" / name).read_text() == session(label)
    assert h.destroyed() and h.fake.stack is None
    assert h.fake.ran("s3", "cp", "s3://bucket/datasets/siftsmall.tar.gz")
    deploy = next(c for c in h.fake.calls if "deploy" in c)
    assert "--exclusively" in deploy and "az=us-east-2a" in deploy and "maxHours=14" in deploy
    destroy = next(c for c in h.fake.calls if "destroy" in c)
    assert "--exclusively" in destroy


def test_a_drifting_extras_run_is_kept_and_reported(h: Harness) -> None:
    h.fake.machines[ARM] = "drift"
    assert h.run("--grid", "extras") == 3
    assert len(h.published()) == 2 and h.said("DRIFT FLAGGED")


def test_extras_are_not_a_grid(h: Harness) -> None:
    h.fake.grid_ok = False  # nothing may ask for a grid called "extras"
    assert h.run("--grid", "extras") == 0, h.messages
    assert h.published() == [
        f"extras-siftsmall-{ARM}-20270105-aaaaaaa.json",
        f"extras-siftsmall-{X86}-20270105-aaaaaaa.json",
    ]
    assert h.fake.ran("cat-file", "HEAD:bench/extras.py")


def test_the_server_benchmark_is_not_a_grid(h: Harness) -> None:
    h.fake.grid_ok = False
    assert h.run("--grid", "server") == 0, h.messages
    assert len(h.published()) == 2 and h.published()[0].startswith("server-siftsmall-")
    assert h.fake.ran("cat-file", "HEAD:bench/server.py")


def _corrupt(h: Harness) -> None:
    (h.repo / "data/downloads/siftsmall.tar.gz").write_text("other")


CHECKS = {
    "grid": lambda h: setattr(h.fake, "grid_ok", False),
    "grid not committed": lambda h: setattr(h.fake, "grid_committed", False),
    "dirty": lambda h: h.fake.git.update(status=" M x"),
    "not pushed": lambda h: h.fake.git.update(branch=""),
    "archive missing": lambda h: (h.repo / "data/downloads/siftsmall.tar.gz").unlink(),
    "archive corrupt": _corrupt,
    "no npm ci": lambda h: (h.repo / "infra/node_modules/.bin/cdk").unlink(),
    "credentials": lambda h: setattr(h.fake, "credentials_ok", False),
    "no base stack": lambda h: setattr(h.fake, "base", None),
    "stack exists": lambda h: setattr(h.fake, "stack", {}),
    "quota": lambda h: setattr(h.fake, "quota", 8.0),
    "no zone": lambda h: setattr(h.fake, "zones", []),
}


@pytest.mark.parametrize("broken", CHECKS)
def test_a_failed_check_creates_nothing(h: Harness, broken: str) -> None:
    CHECKS[broken](h)
    assert h.run() == 2
    assert not h.fake.ran("npx") and not h.fake.ran("s3", "cp")


def test_bad_arguments_are_refused(h: Harness) -> None:
    assert cloud.main(["run", "--grid", "../x", "--dataset", "siftsmall"], h.cloud) == 2
    assert h.run("--max-hours", "48") == 2
    assert not h.fake.calls


def test_dry_run_calls_neither_aws_nor_cdk(h: Harness) -> None:
    assert h.run("--dry-run") == 0
    assert not [c for c in h.fake.calls if c[0] in ("aws", "npx")]
    assert h.said("$9.04")  # (0.357 + 0.289) * 14


@pytest.mark.parametrize("answer", ["", "y", "no"])
def test_anything_but_yes_starts_nothing(h: Harness, answer: str) -> None:
    h.answer = answer
    assert h.run() == 2
    assert not h.fake.ran("npx") and not h.fake.ran("s3", "cp")


def test_failed_deploy_tears_down(h: Harness) -> None:
    h.fake.deploy_ok = False
    assert h.run() == 1
    assert h.destroyed()


@pytest.mark.parametrize("ending", ["fail", "gone", "invalid", "dirty", "badname"])
def test_one_bad_machine_still_collects_the_other(h: Harness, ending: str) -> None:
    h.fake.machines[ARM] = ending
    assert h.run() == 1
    assert h.published() == [BOTH[1]]
    assert h.destroyed()
    assert not (h.repo / "escape.json").exists()


def test_drift_keeps_the_file_and_exits_3(h: Harness) -> None:
    h.fake.machines[X86] = "drift"
    assert h.run() == 3
    assert h.published() == BOTH and h.destroyed()


def test_ctrl_c_while_waiting_tears_down(h: Harness) -> None:
    h.fake.machines[X86] = "busy"
    h.interrupt_on_sleep = True
    assert h.run() == 1
    assert h.destroyed() and h.said("collect")


def test_a_short_outage_is_retried(h: Harness) -> None:
    h.fake.poll_errors = ["Could not connect"] * 3
    assert h.run() == 0
    assert h.published() == BOTH


@pytest.mark.parametrize(
    "errors", [["Could not connect"] * cloud.MAX_FAILED_POLLS, ["ExpiredToken: expired"]]
)
def test_lost_contact_leaves_the_machines_alone(h: Harness, errors: list[str]) -> None:
    h.fake.errors_after_start = list(errors)
    assert h.run() == 4
    assert not h.destroyed()
    assert h.said(f"collect {h.run_id()}")


def test_collect_after_lost_contact_finishes_the_job_and_is_repeatable(h: Harness) -> None:
    h.fake.machines = {X86: "busy", ARM: "busy"}
    original = h.fake._aws

    def drop_after_start(cmd):
        if cmd[1:3] == ["ssm", "get-command-invocation"]:
            return 255, "", "token has expired"
        return original(cmd)

    h.fake._aws = drop_after_start
    assert h.run() == 4
    run_id = h.run_id()

    # The machines finish while nobody watches.
    h.fake._aws = original
    h.fake.machines = {X86: "ok", ARM: "ok"}
    for label in (X86, ARM):
        h.fake._start({"label": [label], "runId": [run_id]})
    assert cloud.main(["collect", run_id], h.cloud) == 0
    assert h.published() == BOTH and h.destroyed()

    h.fake.calls.clear()
    assert cloud.main(["collect", run_id], h.cloud) == 0
    assert h.published() == BOTH  # no -r2 copies
    assert not h.destroyed()


def test_collect_never_destroys_a_later_runs_stack(h: Harness) -> None:
    assert h.run() == 0
    h.fake.stack = {"X86InstanceId": "i-new", "ArmInstanceId": "i-newer"}
    h.fake.calls.clear()
    assert cloud.main(["collect", h.run_id()], h.cloud) == 0
    assert not h.destroyed()


def test_collect_of_a_failed_deploy_leaves_a_later_stack_alone(h: Harness) -> None:
    h.fake.deploy_ok = False
    assert h.run() == 1
    h.fake.stack = {"X86InstanceId": "i-new", "ArmInstanceId": "i-newer"}
    h.fake.calls.clear()
    assert cloud.main(["collect", h.run_id()], h.cloud) == 1
    assert not h.destroyed() and h.said("bench-down")


@pytest.mark.parametrize("interruption", [KeyboardInterrupt, cloud.RunFailed])
def test_a_stuck_machine_survives_a_later_interruption(h: Harness, interruption) -> None:
    h.fake.machines = {X86: "kept", ARM: "busy"}

    def stop(_: float) -> None:
        raise interruption

    h.cloud.sleep = stop
    assert h.run() == 1
    assert not h.destroyed() and h.said("bench-down")


def test_commands_are_sent_as_the_stacks_role(h: Harness) -> None:
    assert h.run() == 0
    ssm = [c for c in h.fake.calls if "ssm" in c]
    assert ssm and all(c[0] == "env" for c in ssm)


def test_a_refused_command_says_why(h: Harness) -> None:
    h.cloud.use_operator = lambda _arn: None  # as before the role: sent with the login itself
    assert h.run() == 1
    assert h.said("AccessDenied") and h.destroyed()


def test_the_command_output_is_kept_for_a_failed_machine(h: Harness) -> None:
    h.fake.machines[ARM] = "gone"
    assert h.run() == 1
    assert (h.repo / "bench/work/cloud" / h.run_id() / ARM / "ssm.log").exists()


def test_lost_contact_before_any_command_tears_down(h: Harness) -> None:
    h.fake.poll_errors = ["ExpiredToken: expired"]
    h.cloud.check_aws = lambda: ("bucket", "us-east-2a")
    for name in ("siftsmall.tar.gz",):
        h.fake.s3[f"s3://bucket/datasets/{name}"] = "old"
    assert h.run() == 4
    assert h.destroyed()


def test_a_changed_archive_is_uploaded_again(h: Harness) -> None:
    url = "s3://bucket/datasets/siftsmall.tar.gz"
    h.fake.s3[url], h.fake.digests[url] = "archive", "0" * 64
    assert h.run() == 0
    assert h.fake.ran("s3", "cp", url)
    h.fake.calls.clear()
    assert h.run() == 0
    assert not h.fake.ran("s3", "cp", url)


def test_collect_of_an_unknown_run(h: Harness) -> None:
    assert cloud.main(["collect", "nope"], h.cloud) == 2


@pytest.mark.parametrize("ending", ["kept", "silent-stuck"])
def test_a_machine_holding_the_only_copy_is_not_destroyed(h: Harness, ending: str) -> None:
    h.fake.machines[ARM] = ending
    assert h.run() == 1
    assert h.published() == [BOTH[1]]
    assert not h.destroyed() and h.said("bench-down")


def test_failed_teardown_exits_5_and_names_what_is_up(h: Harness) -> None:
    h.fake.destroy_ok = False
    assert h.run() == 5
    assert h.said("TEARDOWN FAILED") and h.said("i-arm") and h.said("bench-down")
    assert h.published() == BOTH


def test_an_unexpected_error_still_tears_down(h: Harness) -> None:
    def boom(_state: dict) -> dict:
        raise ZeroDivisionError

    h.cloud.wait = boom
    with pytest.raises(ZeroDivisionError):
        h.run()
    assert h.destroyed()


def test_publish_never_overwrites(tmp_path: Path) -> None:
    source = tmp_path / NAME
    source.write_text("new")
    results = tmp_path / "results"
    first = cloud.publish(source, results, X86)
    first.write_text("old")
    second = cloud.publish(source, results, X86)
    assert first.read_text() == "old"
    assert second.name.endswith("-aaaaaaa-r2.json") and second.read_text() == "new"
    assert cloud.publish(source, results, X86) == second


def test_an_unexpected_file_name_is_refused() -> None:
    with pytest.raises(cloud.RunFailed):
        cloud.published_name("sweep-x.json", X86)


def test_a_missing_program_is_an_error_not_a_crash(tmp_path: Path) -> None:
    assert cloud.run_command(["no-such-program-xyz"], cwd=tmp_path).returncode == 127
