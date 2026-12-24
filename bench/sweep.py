"""One headless benchmark session (ADR 0010): every library over a grid, one merged results file.

    uv run python sweep.py --grid grids/siftsmall-smoke.json --dataset siftsmall

This is the exact command bench/cloud.py will run through SSM in M12. No prompts, no plots
(analyze.py makes those locally from the committed results).

Order: verify data → drift check start (siftsmall reference point per library, ADR 0010
Amendment 2) → one subprocess per (library, M, ef_construction[, vindex variant]) unit → drift check end →
merge (which also checks every vindex variant returned the default's ids, ADR 0001).
The merge computes tie-aware recall for every point from the ids the producers wrote (float64,
bench/recall.py), checks each producer's id recall, and writes
bench/results/sweep-<dataset>-<grid>-<date>-<sha>.json (never overwriting).

Resumable: units live in bench/work/<session-id>/; a rerun of the same command skips finished
units. The session id depends on the dataset and the grid content; resuming on a different
commit is refused (use --fresh to start over).

Pinning: on Linux every subprocess runs under `taskset -c <cpu>` (its SMT siblings stay idle,
since nothing else runs). On macOS the producers set QoS user-interactive themselves.

Provenance (ADR 0010 citability): sweep.py builds vindex-bench itself (release preset) at the
start of every invocation, so the binary matches the tree it records; each invocation's host
block (power, pinning) is kept; a finished session is never silently reused.

Exit codes: 0 ok · 1 a unit failed (state kept; rerun to resume) · 2 bad arguments or grid ·
3 drift check flagged (the results file is still written, with drift.flagged = true) ·
4 merge or validation failed (not resumable: rerunning changes nothing; investigate, then --fresh).
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import platform
import shutil
import subprocess
import sys
import time
from dataclasses import dataclass
from datetime import UTC, datetime
from pathlib import Path

import numpy as np

import datasets
import envinfo
import hnswlib_envs
import recall
import schema

BENCH = Path(__file__).resolve().parent
LIBRARIES = ("vindex", "hnswlib-shipped", "hnswlib-portable", "faiss")
GRID_KEYS = {
    "name", "k", "runs", "warmup", "min_sample_seconds", "seed", "ef_search", "builds",
    "libraries", "drift", "spread", "max_queries", "rounds",
}  # fmt: skip
EXIT_UNIT_FAILED, EXIT_BAD_ARGS, EXIT_DRIFT, EXIT_NOT_RESUMABLE = 1, 2, 3, 4

# M4 ablations (ADR 0001): the vindex variants vindex-bench builds, by unit-key name ("" is the
# default). Each changes one thing; mirrors supported_variants() in tools/bench_variant.cpp, except
# "kernel" (M5, M12b): runs the default graph with VINDEX_KERNEL set. Its ids match the default's
# only on integer data such as SIFT, where L2² is exact in float (ADR 0010, Amendment 4).
BASELINE = {"links": "flat", "visited": "generation", "prefetch": "off", "kernel": "auto"}
VARIANTS = {
    "": BASELINE,
    "nested": {**BASELINE, "links": "nested"},
    "unordered": {**BASELINE, "visited": "unordered"},
    "bitset": {**BASELINE, "visited": "bitset"},
    "prefetch-next": {**BASELINE, "prefetch": "next"},
    "prefetch-all": {**BASELINE, "prefetch": "all"},
    "scalar": {**BASELINE, "kernel": "scalar"},
    "avx2": {**BASELINE, "kernel": "avx2"},  # x86 only: skipped on ARM
}


# After a build's variants, the default runs again (unit "default-end"): the gap between the two
# default runs measures how much the machine moved during the variants (analyze.py's noise floor).
CLOSING_DEFAULT = "default-end"


def variant_name(spec: object) -> str:
    """A grid's variant entry ({} = the default; omitted keys keep the default) → its name."""
    if not isinstance(spec, dict) or set(spec) - set(BASELINE):
        raise GridError(f"variants: expected an object with keys from {sorted(BASELINE)}")
    full = {**BASELINE, **spec}
    for name, v in VARIANTS.items():
        if v == full:
            return name
    supported = "; ".join(",".join(f"{k}={x}" for k, x in v.items()) for v in VARIANTS.values())
    raise GridError(
        f"variants: {full} is not built (each changes one thing); supported: {supported}"
    )


class GridError(ValueError):
    """The grid file does not follow the rules in this module's docstring."""


def _now() -> str:
    return datetime.now(UTC).strftime("%Y-%m-%dT%H:%M:%SZ")


def _posint(x: object, what: str, minimum: int = 1) -> int:
    if not isinstance(x, int) or isinstance(x, bool) or x < minimum:
        raise GridError(f"{what}: expected an integer >= {minimum}, got {x!r}")
    return x


def _number(x: object, what: str, *, positive: bool) -> float:
    if not isinstance(x, (int, float)) or isinstance(x, bool) or x < 0 or (positive and x == 0):
        raise GridError(f"{what}: expected a number {'> 0' if positive else '>= 0'}, got {x!r}")
    return float(x)


def _decimal(x: float) -> str:
    """Plain decimal for a command line: str(1e-05) is '1e-05', which the C++ parser rejects."""
    return f"{float(x):.6f}"


def arch() -> str:
    m = platform.machine().lower()
    return {"aarch64": "arm64", "amd64": "x86_64"}.get(m, m)


def validate_grid(grid: object) -> dict:
    """Checks a grid file's content; returns it. Raises GridError naming the first problem."""
    if not isinstance(grid, dict):
        raise GridError("grid: expected a JSON object")
    unknown = set(grid) - GRID_KEYS
    if unknown:
        raise GridError(f"grid: unknown keys {sorted(unknown)}")
    for key in ("name", "k", "runs", "warmup", "ef_search", "builds", "libraries", "drift"):
        if key not in grid:
            raise GridError(f"grid: missing '{key}'")
    if not isinstance(grid["name"], str) or not grid["name"]:
        raise GridError("name: expected a non-empty string")
    k = _posint(grid["k"], "k")
    _posint(grid["runs"], "runs")
    _posint(grid["warmup"], "warmup", 0)
    _posint(grid.get("seed", 100), "seed", 0)
    rounds = _posint(grid.get("rounds", 1), "rounds")
    if rounds > 1 and len(grid.get("libraries", {}).get("vindex", {}).get("variants", [])) < 2:
        raise GridError("rounds: only for an ablation (libraries.vindex.variants with 2 or more)")
    _number(grid.get("min_sample_seconds", 0.0), "min_sample_seconds", positive=False)
    if "max_queries" in grid:
        _posint(grid["max_queries"], "max_queries")
    efs = grid["ef_search"]
    if not isinstance(efs, list) or not efs:
        raise GridError("ef_search: expected a non-empty list")
    for ef in efs:
        if _posint(ef, "ef_search[]") < k:
            raise GridError(f"ef_search: every ef must be >= k ({k}), got {ef}")
    builds = grid["builds"]
    if not isinstance(builds, dict) or set(builds) != {"M", "ef_construction"}:
        raise GridError("builds: expected {'M': [...], 'ef_construction': [...]}")
    for key, minimum in (("M", 2), ("ef_construction", 1)):
        if not isinstance(builds[key], list) or not builds[key]:
            raise GridError(f"builds.{key}: expected a non-empty list")
        for v in builds[key]:
            _posint(v, f"builds.{key}[]", minimum)
    libs = grid["libraries"]
    if not isinstance(libs, dict) or not libs:
        raise GridError("libraries: expected a non-empty object")
    for name, opts in libs.items():
        if name not in LIBRARIES:
            raise GridError(f"libraries: unknown library '{name}' (expected one of {LIBRARIES})")
        allowed = {"configs_by_arch", "variants"} if name == "vindex" else {"configs_by_arch"}
        if not isinstance(opts, dict) or set(opts) - allowed:
            raise GridError(f"libraries.{name}: only {sorted(allowed)} allowed")
        if "variants" in opts:
            variants = opts["variants"]
            if not isinstance(variants, list) or not variants:
                raise GridError("libraries.vindex.variants: expected a non-empty list")
            names = [variant_name(v) for v in variants]
            if len(set(names)) != len(names):
                raise GridError("libraries.vindex.variants: a variant is listed twice")
            if "" not in names:
                raise GridError(
                    "libraries.vindex.variants: must include the default ({}): every variant "
                    "is compared with it"
                )
        for a, configs in opts.get("configs_by_arch", {}).items():
            if not isinstance(configs, list) or not configs:
                raise GridError(f"libraries.{name}.configs_by_arch.{a}: expected a non-empty list")
            for c in configs:
                if not isinstance(c, dict) or set(c) != {"M", "ef_construction"}:
                    raise GridError(
                        f"libraries.{name}.configs_by_arch.{a}: each entry needs exactly "
                        "M and ef_construction"
                    )
                _posint(c["M"], "M", 2)
                _posint(c["ef_construction"], "ef_construction")
    drift = grid["drift"]
    if not isinstance(drift, dict) or set(drift) != {
        "dataset", "M", "ef_construction", "ef_search", "threshold"
    }:  # fmt: skip
        raise GridError("drift: expected dataset, M, ef_construction, ef_search and threshold")
    _posint(drift["M"], "drift.M", 2)
    _posint(drift["ef_construction"], "drift.ef_construction")
    if _posint(drift["ef_search"], "drift.ef_search") < k:
        raise GridError(f"drift.ef_search must be >= k ({k})")
    _number(drift["threshold"], "drift.threshold", positive=True)
    spread = grid.get("spread", {})
    if not isinstance(spread, dict) or set(spread) - {"threshold", "max_reruns"}:
        raise GridError("spread: only 'threshold' and 'max_reruns' are allowed")
    _number(spread.get("threshold", 0.10), "spread.threshold", positive=True)
    _posint(spread.get("max_reruns", 2), "spread.max_reruns", 0)
    return grid


@dataclass(frozen=True)
class Unit:
    library: str
    m: int
    ef_construction: int
    variant: str = ""  # vindex only: a VARIANTS name; "" is the default
    round: int = 0  # ablations with rounds > 1: which round-robin pass (0-based)

    @property
    def key(self) -> str:
        lib = f"{self.library}[{self.variant}]" if self.variant else self.library
        suffix = f"-round{self.round + 1}" if self.round else ""
        return f"{lib}-M{self.m}-efc{self.ef_construction}{suffix}"

    @property
    def variant_dict(self) -> dict[str, str]:
        """What vindex-bench must report as its variant: every key except the kernel."""
        full = BASELINE if self.variant == CLOSING_DEFAULT else VARIANTS[self.variant]
        return {k: v for k, v in full.items() if k != "kernel"}

    @property
    def kernel(self) -> str:
        return VARIANTS.get(self.variant, BASELINE)["kernel"]

    @property
    def variant_spec(self) -> str:
        """The --variant argument for vindex-bench."""
        return ",".join(f"{k}={v}" for k, v in self.variant_dict.items())


def units_for(grid: dict, machine_arch: str) -> list[Unit]:
    """Every (library, M, ef_construction) to run, in grid order (libraries outermost)."""
    out = []
    for lib, opts in grid["libraries"].items():
        limited = opts.get("configs_by_arch", {}).get(machine_arch)
        configs = (
            [(c["M"], c["ef_construction"]) for c in limited]
            if limited is not None
            else [(m, e) for m in grid["builds"]["M"] for e in grid["builds"]["ef_construction"]]
        )
        variants = [variant_name(v) for v in opts.get("variants", [{}])]
        if machine_arch == "arm64":
            variants = [v for v in variants if v != "avx2"]
        rounds = grid.get("rounds", 1) if len(variants) > 1 else 1
        for m, e in configs:
            if rounds == 1:
                # Variants of one build run back to back; with more than one, the default runs
                # again at the end to measure how much the machine moved meanwhile.
                closing = [CLOSING_DEFAULT] if len(variants) > 1 else []
                out.extend(Unit(lib, m, e, v) for v in variants + closing)
                continue
            # Round robin (ADR 0010 Amendment 3): every variant once per round, the order
            # reversed in alternate rounds, so a machine that speeds up or slows down during the
            # session moves every variant alike; analyze.py compares within each round.
            for r in range(rounds):
                order = variants if r % 2 == 0 else variants[::-1]
                out.extend(Unit(lib, m, e, v, r) for v in order)
    return out


def compared_kernels(grid: dict) -> set[str]:
    """The kernels the grid's variants ask for by name."""
    variants = grid["libraries"].get("vindex", {}).get("variants", [])
    return {VARIANTS[variant_name(v)]["kernel"] for v in variants} - {"auto"}


def drift_summary(start: dict[str, float], end: dict[str, float], threshold: float) -> dict:
    """max over libraries of max(start, end) / min(start, end) - 1, so a slowdown and a speedup
    of the same size count the same; flagged when it exceeds the threshold."""
    if set(start) != set(end):
        raise ValueError(f"drift: start has {sorted(start)}, end has {sorted(end)}")
    changes = [max(start[lib], end[lib]) / min(start[lib], end[lib]) - 1 for lib in start]
    max_change = max(changes) if changes else None
    return {
        "threshold": threshold,
        "start": start,
        "end": end,
        "max_change": max_change,
        "flagged": max_change is not None and max_change > threshold,
    }


def session_id(dataset: str, grid_bytes: bytes) -> str:
    return hashlib.sha256(dataset.encode() + b"\0" + grid_bytes).hexdigest()[:16]


class Sweep:
    """One session. `command_for` can be replaced in tests (fake producers)."""

    def __init__(
        self,
        grid: dict,
        grid_bytes: bytes,
        dataset: str,
        *,
        data_dir: Path,
        work_root: Path,
        vindex_bench: Path,
        cpu: int | None,
        fresh: bool = False,
        build_vindex: bool = True,
        no_pin: bool = False,
        log=print,
    ) -> None:
        self.grid, self.dataset, self.data_dir = grid, dataset, data_dir
        self.grid_sha = hashlib.sha256(grid_bytes).hexdigest()
        self.id = session_id(dataset, grid_bytes)
        self.work = work_root / self.id
        self.vindex_bench = vindex_bench
        self.build_vindex = build_vindex
        self.log = log
        # hnswlib is measured from its own environments (hnswlib_envs.py), not this one.
        self.env = envinfo.collect_env(packages=("numpy", "faiss-cpu"))
        linux = sys.platform.startswith("linux")
        if linux and cpu is not None and not no_pin and not shutil.which("taskset"):
            raise GridError("taskset not found: ADR 0010 pins every Linux run (or pass --no-pin)")
        self.taskset = (
            ["taskset", "-c", str(cpu)] if linux and cpu is not None and not no_pin else []
        )
        self.cpu = cpu if self.taskset else None
        if fresh and self.work.exists():
            shutil.rmtree(self.work)
        self.state_path = self.work / "session.json"
        self.state = self._load_state()

    # ---- state ----

    def _load_state(self) -> dict:
        if self.state_path.exists():
            state = json.loads(self.state_path.read_text())
            if state.get("finished_utc"):
                raise GridError(
                    f"session {self.id} already finished at {state['finished_utc']}: rerun with "
                    "--fresh to measure again (a flagged session must be remeasured, not reused)"
                )
            if state["git_commit"] != self.env["git_commit"]:
                raise GridError(
                    f"work dir {self.work} belongs to commit {state['git_commit'][:7]}, this is "
                    f"{self.env['git_commit'][:7]}: rerun with --fresh to start a new session"
                )
            state["resumes"].append(_now())
            return state
        return {
            "id": self.id,
            "git_commit": self.env["git_commit"],
            "started_utc": _now(),
            "resumes": [],
            "stages": {},
            "hosts": [],
        }

    def _save_state(self) -> None:
        self.work.mkdir(parents=True, exist_ok=True)
        self.state_path.write_text(json.dumps(self.state, indent=2, sort_keys=True) + "\n")

    def _add_stage(self, name: str, seconds: float) -> None:
        self.state["stages"][name] = self.state["stages"].get(name, 0.0) + seconds
        self._save_state()

    # ---- commands ----

    def pinning(self) -> str:
        if self.taskset:
            sib = envinfo.thread_siblings(self.cpu)
            others = [c for c in (sib or []) if c != self.cpu]
            note = f" (SMT siblings {','.join(map(str, others))} idle)" if others else ""
            return f"taskset:{self.cpu}{note}"
        if sys.platform == "darwin":
            return "none (macOS QoS user-interactive)"
        return "none"

    def command_for(self, unit: Unit, dataset: str, efs: list[int], out: Path, ids: Path) -> list:
        g, spread = self.grid, self.grid.get("spread", {})
        common = [
            "--dataset", dataset, "--data-dir", str(self.data_dir),
            "--m", str(unit.m), "--ef-construction", str(unit.ef_construction),
            "--ef-search", ",".join(map(str, efs)), "--k", str(g["k"]),
            "--runs", str(g["runs"]), "--warmup", str(g["warmup"]),
            "--seed", str(g.get("seed", 100)),
            "--min-sample-seconds", _decimal(g.get("min_sample_seconds", 0.0)),
            "--spread-threshold", _decimal(spread.get("threshold", 0.10)),
            "--max-reruns", str(spread.get("max_reruns", 2)),
            "--ids-dir", str(ids), "--out", str(out),
        ]  # fmt: skip
        if "max_queries" in g:
            common += ["--max-queries", str(g["max_queries"])]
        if unit.library == "vindex":
            variant = ["--variant", unit.variant_spec] if unit.variant else []
            return [str(self.vindex_bench), "--algorithm", "hnsw", *common, *variant]
        if unit.library == "faiss":
            return [sys.executable, str(BENCH / "run_faiss.py"), *common]
        build = unit.library.removeprefix("hnswlib-")
        env = hnswlib_envs.ensure(build)
        return [
            str(env.python), str(BENCH / "run_hnswlib.py"), *common,
            "--build", build, "--build-flags", env.flags,
        ]  # fmt: skip

    def run_unit(self, unit: Unit, dataset: str, efs: list[int], where: Path) -> dict:
        """Runs one unit unless `where/unit.json` already holds a valid run; returns that run."""
        out, ids = where / "unit.json", where / "ids"
        if out.exists():
            try:
                doc = json.loads(out.read_text())
                schema.validate(doc)
                self.log(f"  skip {unit.key} ({dataset}): already done")
                return doc
            except (json.JSONDecodeError, schema.SchemaError):
                out.unlink()
        where.mkdir(parents=True, exist_ok=True)
        cmd = self.taskset + self.command_for(unit, dataset, efs, out, ids)
        self.log(f"  run  {unit.key} ({dataset})")
        start = time.perf_counter()
        env = {
            k: v for k, v in os.environ.items() if k not in ("VINDEX_FORCE_SCALAR", "VINDEX_KERNEL")
        }
        if unit.kernel != "auto":
            env["VINDEX_KERNEL"] = unit.kernel
        with (where / "log.txt").open("w") as log:
            rc = subprocess.run(
                cmd, stdout=log, stderr=subprocess.STDOUT, env=env, check=False
            ).returncode
        (where / "elapsed_s").write_text(f"{time.perf_counter() - start:.3f}\n")
        if rc != 0 or not out.exists():
            raise RuntimeError(f"{unit.key} on {dataset} failed (exit {rc}); see {where}/log.txt")
        doc = json.loads(out.read_text())
        schema.validate(doc)
        return doc

    # ---- stages ----

    def drift(self, phase: str) -> dict[str, float]:
        d = self.grid["drift"]
        values = {}
        for lib in self.grid["libraries"]:
            unit = Unit(lib, d["M"], d["ef_construction"])
            doc = self.run_unit(
                unit, d["dataset"], [d["ef_search"]], self.work / f"drift-{phase}" / lib
            )
            values[lib] = doc["points"][0]["qps"]["median"]
        return values

    def _elapsed(self, subdir: str) -> float:
        """Wall time of every unit under work/<subdir>, across all invocations (resume-safe)."""
        return sum(float(f.read_text()) for f in (self.work / subdir).glob("*/elapsed_s"))

    def setup(self) -> None:
        """Builds what the session measures, before the first measurement: vindex-bench from
        this tree (release preset) and the hnswlib environments."""
        t = time.perf_counter()
        if "vindex" in self.grid["libraries"]:
            if self.build_vindex:
                self.log("  build vindex-bench (release preset)")
                if not (envinfo.REPO / "build/release/CMakeCache.txt").exists():
                    subprocess.run(["cmake", "--preset", "release"], cwd=envinfo.REPO, check=True,
                                   stdout=subprocess.DEVNULL)  # fmt: skip
                subprocess.run(
                    ["cmake", "--build", "--preset", "release", "--target", "vindex-bench"],
                    cwd=envinfo.REPO, check=True, stdout=subprocess.DEVNULL,
                )  # fmt: skip
            elif not self.vindex_bench.exists():
                raise RuntimeError(f"{self.vindex_bench} not found")
        for lib in self.grid["libraries"]:
            if lib.startswith("hnswlib-"):
                hnswlib_envs.ensure(lib.removeprefix("hnswlib-"))
        self._add_stage("setup_s", time.perf_counter() - t)

    def run(self, out_dir: Path) -> tuple[Path, dict]:
        invocation_start = time.perf_counter()
        # One host block per invocation: power or pinning changing between resumes is visible.
        self.state["hosts"].append({"at_utc": _now(), **self.host()})
        self.state["vindex_bench_built_by_sweep"] = self.build_vindex
        self._save_state()
        try:
            t = time.perf_counter()
            # Only checks the files load; the session dataset itself is loaded again at merge.
            datasets.load(self.dataset, self.data_dir, self.grid.get("max_queries"))
            datasets.load(self.grid["drift"]["dataset"], self.data_dir)
            self._add_stage("load_data_s", time.perf_counter() - t)
            self.setup()

            start = self.drift("start")
            runs = []
            for u in units_for(self.grid, arch()):
                where = self.work / "units" / u.key
                runs.append((u, self.run_unit(u, self.dataset, self.grid["ef_search"], where)))
            end = self.drift("end")

            t = time.perf_counter()
            ds = datasets.load(self.dataset, self.data_dir, self.grid.get("max_queries"))
            drift = drift_summary(start, end, self.grid["drift"]["threshold"])
            session = self.merge(ds, runs, drift)
            self._add_stage("merge_s", time.perf_counter() - t)
        finally:
            self._add_stage("total_s", time.perf_counter() - invocation_start)
        session["session"]["stages"] = {
            **self.state["stages"],
            "drift_start_s": self._elapsed("drift-start"),
            "units_s": self._elapsed("units"),
            "drift_end_s": self._elapsed("drift-end"),
        }
        session["session"]["finished_utc"] = _now()
        schema.validate(session)
        name = f"sweep-{self.dataset}-{self.grid['name']}"
        path = envinfo.write_results(
            session,
            out_dir / f"{name}-{envinfo.date_stamp(self.env)}-{envinfo.short_sha(self.env)}.json",
        )
        self.state["finished_utc"] = session["session"]["finished_utc"]
        self._save_state()
        return path, session

    def host(self) -> dict:
        return envinfo.host_info(self.pinning(), cpu=self.cpu or 0)

    def _host_block(self, merged: list[dict]) -> dict:
        """The first invocation's host block. On macOS, pinning is what the producers actually
        got (their QoS call can fail), not what was asked for."""
        host = {key: v for key, v in self.state["hosts"][0].items() if key != "at_utc"}
        if not self.taskset:
            seen = sorted({r["producer_env"].get("pinning", "unknown") for r in merged})
            host["pinning"] = "; ".join(seen)
        return host

    def merge(self, ds: datasets.Dataset, runs: list[tuple[Unit, dict]], drift: dict) -> dict:
        k = self.grid["k"]
        merged = []
        for unit, doc in runs:
            dsi = doc["dataset"]
            if (dsi["name"], dsi["n_queries"], doc["config"]["k"]) != (ds.name, len(ds.queries), k):
                raise ValueError(
                    f"{unit.key}: ran on {dsi['name']} with {dsi['n_queries']} queries and "
                    f"k={doc['config']['k']}, the session is {ds.name}/{len(ds.queries)}/k={k}"
                )
            ids_dir = self.work / "units" / unit.key / "ids"
            for p in doc["points"]:
                ids = np.load(ids_dir / f"ids_ef{p['params']['ef_search']}.npy")
                mine = recall.id_recall(ids, ds.groundtruth, k)
                if abs(mine - p["recall_at_k"]) > 1e-9:
                    raise ValueError(
                        f"{unit.key} ef={p['params']['ef_search']}: producer reported recall "
                        f"{p['recall_at_k']}, its ids give {mine}"
                    )
                tie = recall.tie_aware_recall(
                    ids, ds.queries, ds.base, ds.groundtruth, k, ds.metric
                )
                # Every id hit is also a tie-aware hit; below by more than rounding is a bug.
                if tie < mine - 1e-9:
                    raise ValueError(
                        f"{unit.key} ef={p['params']['ef_search']}: tie-aware recall {tie} is "
                        f"below id recall {mine}"
                    )
                p["recall_at_k_tie_aware"] = tie
            if unit.variant and doc.get("variant") != unit.variant_dict:
                raise ValueError(
                    f"{unit.key}: the run reports variant {doc.get('variant')}, "
                    f"expected {unit.variant_dict}"
                )
            kernel = doc["distance_kernel"]
            if (
                unit.library == "vindex"
                and unit.kernel == "auto"
                and kernel in compared_kernels(self.grid)
            ):
                raise ValueError(
                    f"{unit.key}: ran on {kernel} kernels, so the {kernel} variant has nothing to "
                    "compare with"
                )
            if unit.kernel not in ("auto", kernel):
                raise ValueError(
                    f"{unit.key}: the run reports kernel {kernel}, expected {unit.kernel}"
                )
            run = {
                key: v
                for key, v in doc.items()
                if key not in ("schema_version", "kind", "dataset", "env")
            }
            run["producer_env"] = doc["env"]
            run["sweep_unit"] = unit.key
            run["sweep_round"] = unit.round + 1
            merged.append(run)
        self.check_variants_agree([unit for unit, _ in runs])
        return {
            "schema_version": 2,
            "kind": "session",
            "name": f"sweep-{self.dataset}-{self.grid['name']}",
            "dataset": {
                "name": ds.name,
                "n_base": int(ds.base.shape[0]),
                "n_queries": len(ds.queries),
                "dims": int(ds.base.shape[1]),
                "metric": ds.metric,
            },
            "env": self.env,
            "host": self._host_block(merged),
            "config": {
                "grid": self.grid["name"],
                "grid_sha256": self.grid_sha,
                "grid_content": self.grid,
            },
            "session": {
                "id": self.id,
                "started_utc": self.state["started_utc"],
                "finished_utc": None,
                "resumes": self.state["resumes"],
                "hosts": self.state["hosts"],
                "vindex_bench_built_by_sweep": self.state["vindex_bench_built_by_sweep"],
                "complete": True,
                "stages": {},
                "drift": {
                    "dataset": self.grid["drift"]["dataset"],
                    "params": {
                        "M": self.grid["drift"]["M"],
                        "ef_construction": self.grid["drift"]["ef_construction"],
                        "ef_search": self.grid["drift"]["ef_search"],
                    },
                    **drift,
                },
            },
            "runs": merged,
        }

    def check_variants_agree(self, units: list[Unit]) -> None:
        """Every vindex variant must return the default's ids at every ef (ADR 0001); that is
        what makes comparing them at equal ef a comparison at equal recall (ADR 0010)."""
        for u in units:
            base = Unit("vindex", u.m, u.ef_construction)
            if u.library != "vindex" or u == base:
                continue
            if base not in units:
                raise ValueError(f"{u.key}: no default-variant unit {base.key} to compare with")
            for ef in self.grid["ef_search"]:
                theirs = self.work / "units" / base.key / "ids" / f"ids_ef{ef}.npy"
                mine = self.work / "units" / u.key / "ids" / f"ids_ef{ef}.npy"
                for f in (theirs, mine):
                    if not f.exists():
                        raise ValueError(f"{u.key}: {f} is missing; cannot compare variants")
                if not np.array_equal(np.load(theirs), np.load(mine)):
                    raise ValueError(
                        f"{u.key}: ids at ef{ef} differ from {base.key}; "
                        "the variants must return identical results (ADR 0001)"
                    )


def main(argv: list[str] | None = None) -> int:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawTextHelpFormatter)
    p.add_argument("--grid", type=Path, required=True)
    p.add_argument("--dataset", required=True, choices=("siftsmall", "sift1m", "glove100"))
    p.add_argument("--data-dir", type=Path, default=envinfo.REPO / "data")
    p.add_argument("--out-dir", type=Path, default=BENCH / "results")
    p.add_argument("--work-root", type=Path, default=BENCH / "work")
    p.add_argument("--vindex-bench", type=Path, default=None,
                   help="use this binary instead of building build/release/vindex-bench "
                        "(the session is then not citable)")  # fmt: skip
    p.add_argument("--cpu", type=int, default=1, help="Linux: logical CPU for taskset (default 1)")
    p.add_argument("--fresh", action="store_true", help="discard this session's work dir first")
    p.add_argument("--no-pin", action="store_true", help="Linux: run without taskset (not citable)")
    a = p.parse_args(argv)
    try:
        grid_bytes = a.grid.read_bytes()
        grid = validate_grid(json.loads(grid_bytes))
        if a.dataset == "glove100" and compared_kernels(grid):
            raise GridError(
                "kernel variants need integer data (SIFT): on glove100 the kernels round "
                "differently, so ids can differ (ADR 0010, Amendment 4)"
            )
        default_binary = a.vindex_bench is None
        vindex_bench = a.vindex_bench or envinfo.REPO / "build/release/vindex-bench"
        if not default_binary and "vindex" in grid["libraries"] and not vindex_bench.exists():
            raise GridError(f"{vindex_bench} not found")
        a.out_dir.mkdir(parents=True, exist_ok=True)  # fail now, not after hours of units
        probe = a.out_dir / ".sweep-write-test"
        probe.write_text("")
        probe.unlink()
        sweep = Sweep(
            grid, grid_bytes, a.dataset,
            data_dir=a.data_dir, work_root=a.work_root, vindex_bench=vindex_bench,
            cpu=a.cpu, fresh=a.fresh, build_vindex=default_binary, no_pin=a.no_pin,
        )  # fmt: skip
    except (OSError, json.JSONDecodeError, GridError) as e:
        print(f"sweep.py: {e}", file=sys.stderr)
        return EXIT_BAD_ARGS
    print(f"session {sweep.id} ({sweep.work}), pinning: {sweep.pinning()}")
    try:
        path, session = sweep.run(a.out_dir)
    except (RuntimeError, datasets.DatasetError, subprocess.CalledProcessError) as e:
        print(f"sweep.py: {e}\nrerun the same command to resume", file=sys.stderr)
        return EXIT_UNIT_FAILED
    except (ValueError, schema.SchemaError, OSError) as e:
        print(f"sweep.py: {e}\nnot resumable: rerunning changes nothing", file=sys.stderr)
        return EXIT_NOT_RESUMABLE
    drift = session["session"]["drift"]
    print(
        f"wrote {path}\ndrift max change {drift['max_change']:.3f} (threshold {drift['threshold']})"
    )
    if drift["flagged"]:
        print(
            "sweep.py: drift check FLAGGED: the machine changed speed during the session; "
            "remeasure with --fresh",
            file=sys.stderr,
        )
        return EXIT_DRIFT
    return 0


if __name__ == "__main__":
    sys.exit(main())
