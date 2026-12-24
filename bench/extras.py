"""int8 re-ranking and build scaling (M12b), which sweep.py's sessions don't cover.

    uv run python extras.py --dataset sift1m

Runs vindex-bench five times and writes one file, extras-<dataset>-<date>-<sha>.json:
- int8 with re-rank depths 0, 20, 50 and 100 (pinned on Linux, like a sweep);
- builds with 2, 4 and 8 threads, then 1 (not pinned: a pinned build can't scale).

There is one build per thread count and no drift check, so the scaling is indicative.
Exit codes: 0 ok, 1 a step failed, 2 bad arguments.
"""

from __future__ import annotations

import argparse
import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

import envinfo
import schema

BENCH = Path(__file__).resolve().parent
RERANK_K = (0, 20, 50, 100)
BUILD_THREADS = (2, 4, 8, 1)
COMMON = [
    "--algorithm", "hnsw", "--m", "16", "--ef-construction", "200", "--seed", "100", "--k", "10",
    "--runs", "3", "--warmup", "1",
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


def run_step(cmd: list[str], out: Path) -> dict:
    with out.with_suffix(".log").open("w") as log:
        rc = subprocess.run(cmd, stdout=log, stderr=subprocess.STDOUT, check=False).returncode
    if rc != 0 or not out.exists():
        raise RuntimeError(f"{out.stem} failed (exit {rc}); see {out.with_suffix('.log')}")
    doc = json.loads(out.read_text())
    schema.validate(doc)
    return doc


def main(argv: list[str] | None = None) -> int:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawTextHelpFormatter)
    p.add_argument("--dataset", required=True, choices=("siftsmall", "sift1m"))
    p.add_argument("--data-dir", type=Path, default=envinfo.REPO / "data")
    p.add_argument("--out-dir", type=Path, default=BENCH / "results")
    p.add_argument("--work-root", type=Path, default=BENCH / "work")
    p.add_argument("--vindex-bench", type=Path, help="use this binary instead of building it")
    p.add_argument("--cpu", type=int, default=1, help="Linux: logical CPU for the int8 step")
    a = p.parse_args(argv)

    pin: list[str] = []
    if sys.platform.startswith("linux"):
        if not shutil.which("taskset"):
            print("extras.py: taskset not found (ADR 0010 pins every Linux run)", file=sys.stderr)
            return 2
        pin = ["taskset", "-c", str(a.cpu)]
    env = envinfo.collect_env(packages=())
    a.work_root.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="extras-", dir=a.work_root))
    # ADR 0010 asks for 1 s samples; siftsmall only checks that everything works.
    min_sample = "1.0" if a.dataset == "sift1m" else "0.05"
    runs = []
    try:
        binary = a.vindex_bench or envinfo.REPO / "build/release/vindex-bench"
        if a.vindex_bench is None:
            for cmd in (["--preset", "release"],
                        ["--build", "--preset", "release", "--target", "vindex-bench"]):  # fmt: skip
                subprocess.run(["cmake", *cmd], cwd=envinfo.REPO, check=True,
                               stdout=subprocess.DEVNULL)  # fmt: skip
        for name, prefix, extra in steps(pin):
            print(f"  run  {name}", flush=True)
            out = work / f"{name}.json"
            runs.append(run_step([
                *prefix, str(binary), "--dataset", a.dataset, "--data-dir", str(a.data_dir),
                *COMMON, "--min-sample-seconds", min_sample, *extra, "--out", str(out),
            ], out))  # fmt: skip
        doc = {
            "schema_version": 2,
            "kind": "extras",
            "name": f"extras-{a.dataset}",
            "env": env,
            "host": envinfo.host_info(
                f"int8: {' '.join(pin) or 'none'}; builds: none", cpu=a.cpu if pin else 0
            ),
            "runs": runs,
        }
        schema.validate(doc)
    except (RuntimeError, ValueError, OSError, subprocess.CalledProcessError) as e:
        print(f"extras.py: {e}", file=sys.stderr)
        return 1
    name = f"extras-{a.dataset}-{envinfo.date_stamp(env)}-{envinfo.short_sha(env)}.json"
    path = envinfo.write_results(doc, a.out_dir / name)
    one_thread = runs[-1]["build_seconds"]
    for run in runs[1:]:
        seconds = run["build_seconds"]
        print(f"build, {run['config']['build_threads']} threads: {seconds:.1f} s, "
              f"{one_thread / seconds:.2f}x")  # fmt: skip
    print(f"wrote {path}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
