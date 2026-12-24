"""int8 re-ranking and build scaling (M12b), which sweep.py's sessions don't cover.

    uv run python extras.py --dataset sift1m

Runs vindex-bench and writes one file, extras-<dataset>-<date>-<sha>.json:
- int8 with re-rank depths 0, 20, 50 and 100 (pinned on Linux, like a sweep);
- builds with 2, 4 and 8 threads, then 1 (not pinned: a pinned build can't scale). There is one
  build per thread count, so the scaling is indicative (ADR 0010, Amendment 5).
A siftsmall reference point before and after them is the drift check.
Exit codes: 0 ok, 1 a step failed, 2 bad arguments, 3 drift flagged (the file is still written).
"""

from __future__ import annotations

import argparse
import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

import numpy as np

import datasets
import envinfo
import recall
import schema
import sweep

BENCH = Path(__file__).resolve().parent
K = 10
RERANK_K = (0, 20, 50, 100)
BUILD_THREADS = (2, 4, 8, 1)
DRIFT_THRESHOLD = 0.10  # ADR 0010
COMMON = [
    "--algorithm", "hnsw", "--m", "16", "--ef-construction", "200", "--seed", "100",
    "--k", str(K), "--runs", "3", "--warmup", "1",
]  # fmt: skip


def steps(pin: list[str]) -> list[tuple[str, list[str], list[str]]]:
    """(name, command prefix, vindex-bench arguments), in the order they run."""
    int8 = ["--quant", "int8", "--rerank-k", ",".join(map(str, RERANK_K))]
    # Two ef values are enough to see whether a parallel build costs recall.
    builds = [
        (f"build-{n}", [], ["--build-threads", str(n), "--ef-search", "64,128"])
        for n in BUILD_THREADS
    ]
    return [("int8", pin, int8), *builds]


def add_tie_aware_recall(doc: dict, ids_dir: Path, ds: datasets.Dataset) -> None:
    """Fills in what vindex-bench leaves null, from the ids it wrote."""
    for p in doc["points"]:
        params = p["params"]
        prefix = f"int8-rr{params['rerank_k']}_" if "quant" in params else ""
        ids = np.load(ids_dir / f"ids_{prefix}ef{params['ef_search']}.npy")
        mine = recall.id_recall(ids, ds.groundtruth, K)
        if abs(mine - p["recall_at_k"]) > 1e-9:
            raise ValueError(f"{params}: reported recall {p['recall_at_k']}, its ids give {mine}")
        p["recall_at_k_tie_aware"] = recall.tie_aware_recall(
            ids, ds.queries, ds.base, ds.groundtruth, K, ds.metric
        )


def main(argv: list[str] | None = None) -> int:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawTextHelpFormatter)
    p.add_argument("--dataset", required=True, choices=("siftsmall", "sift1m"))
    p.add_argument("--data-dir", type=Path, default=envinfo.REPO / "data")
    p.add_argument("--out-dir", type=Path, default=BENCH / "results")
    p.add_argument("--work-root", type=Path, default=BENCH / "work")
    p.add_argument("--vindex-bench", type=Path, help="use this binary instead of building it")
    p.add_argument("--cpu", type=int, default=1, help="Linux: logical CPU for the pinned steps")
    a = p.parse_args(argv)

    pin: list[str] = []
    pinning = "none"
    if sys.platform.startswith("linux"):
        if not shutil.which("taskset"):
            print("extras.py: taskset not found (ADR 0010 pins every Linux run)", file=sys.stderr)
            return 2
        pin = ["taskset", "-c", str(a.cpu)]
        idle = [c for c in envinfo.thread_siblings(a.cpu) or [] if c != a.cpu]
        note = f" (SMT siblings {','.join(map(str, idle))} idle)" if idle else ""
        pinning = f"taskset:{a.cpu}{note}"
    try:
        for directory in (a.out_dir, a.work_root):  # fail now, not after the measurements
            directory.mkdir(parents=True, exist_ok=True)
            with tempfile.TemporaryFile(dir=directory):
                pass
    except OSError as e:
        print(f"extras.py: {e}", file=sys.stderr)
        return 2
    env = envinfo.collect_env(packages=("numpy",))
    work = Path(tempfile.mkdtemp(prefix="extras-", dir=a.work_root))
    binary = a.vindex_bench or envinfo.REPO / "build/release/vindex-bench"
    # ADR 0010 asks for 1 s samples; a siftsmall run only checks that everything works.
    min_sample = "1.0" if a.dataset == "sift1m" else "0.05"

    def run(name: str, prefix: list[str], extra: list[str], dataset: str) -> dict:
        print(f"  run  {name}", flush=True)
        out, ids = work / f"{name}.json", work / name / "ids"
        ids.mkdir(parents=True)
        cmd = [
            *prefix, str(binary), "--dataset", dataset, "--data-dir", str(a.data_dir), *COMMON,
            "--min-sample-seconds", min_sample, *extra, "--ids-dir", str(ids), "--out", str(out),
        ]  # fmt: skip
        with (work / f"{name}.log").open("w") as log:
            rc = subprocess.run(cmd, stdout=log, stderr=subprocess.STDOUT, check=False,
                                env=envinfo.default_kernel_env()).returncode  # fmt: skip
        if rc != 0 or not out.exists():
            raise RuntimeError(f"{name} failed (exit {rc}); see {work}/{name}.log")
        doc = json.loads(out.read_text())
        schema.validate(doc)
        return doc

    def reference(phase: str) -> dict[str, float]:
        doc = run(f"drift-{phase}", pin, ["--ef-search", "64"], "siftsmall")
        return {"vindex": doc["points"][0]["qps"]["median"]}

    try:
        if a.vindex_bench is None:
            for cmd in (["--preset", "release"],
                        ["--build", "--preset", "release", "--target", "vindex-bench"]):  # fmt: skip
                subprocess.run(["cmake", *cmd], cwd=envinfo.REPO, check=True,
                               stdout=subprocess.DEVNULL)  # fmt: skip
        host = envinfo.host_info(f"int8: {pinning}; builds: none", cpu=a.cpu if pin else 0)
        start = reference("start")
        runs = [run(name, prefix, extra, a.dataset) for name, prefix, extra in steps(pin)]
        drift = sweep.drift_summary(start, reference("end"), DRIFT_THRESHOLD)
        ds = datasets.load(a.dataset, a.data_dir)
        for (name, _, _), doc in zip(steps(pin), runs, strict=True):
            add_tie_aware_recall(doc, work / name / "ids", ds)
        doc = {
            "schema_version": 2,
            "kind": "extras",
            "name": f"extras-{a.dataset}",
            "env": env,
            "host": host,
            "drift": drift,
            "runs": runs,
        }
        schema.validate(doc)
        name = f"extras-{a.dataset}-{envinfo.date_stamp(env)}-{envinfo.short_sha(env)}.json"
        path = envinfo.write_results(doc, a.out_dir / name)
    except (RuntimeError, ValueError, OSError, subprocess.CalledProcessError) as e:
        print(f"extras.py: {e}", file=sys.stderr)
        return 1
    one_thread = runs[-1]["build_seconds"]
    for doc in runs[1:]:
        seconds = doc["build_seconds"]
        print(f"build, {doc['config']['build_threads']} threads: {seconds:.1f} s, "
              f"{one_thread / seconds:.2f}x")  # fmt: skip
    print(f"wrote {path}\ndrift max change {drift['max_change']:.3f} (threshold {DRIFT_THRESHOLD})")
    if drift["flagged"]:
        print("extras.py: drift check FLAGGED: not citable, rerun it", file=sys.stderr)
        return sweep.EXIT_DRIFT
    return 0


if __name__ == "__main__":
    sys.exit(main())
