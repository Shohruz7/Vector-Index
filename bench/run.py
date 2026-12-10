"""Single-run entry point (`make bench DATASET=...`). The full comparison is bench/sweep.py.

uv run python run.py --library hnswlib --dataset siftsmall
uv run python run.py --library vindex  --dataset sift1m --threads 10
"""

from __future__ import annotations

import argparse
import subprocess
import sys
from pathlib import Path

import datasets
import envinfo

REPO = envinfo.REPO


def main(argv: list[str] | None = None) -> int:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawTextHelpFormatter)
    p.add_argument("--library", choices=("hnswlib", "vindex"), default="hnswlib")
    p.add_argument("--dataset", required=True, choices=("siftsmall", "sift1m", "glove100"))
    p.add_argument("--data-dir", type=Path, default=REPO / "data")
    p.add_argument("--out-dir", type=Path, default=REPO / "bench" / "results")
    p.add_argument("--k", type=int, default=10)
    p.add_argument("--runs", type=int, default=3)
    p.add_argument("--warmup", type=int, default=1)
    p.add_argument("--max-queries", type=int)
    p.add_argument("--m", type=int, default=16)
    p.add_argument("--ef-construction", type=int, default=200)
    p.add_argument("--threads", type=int, default=1, help="vindex only")
    a = p.parse_args(argv)

    if a.library == "vindex":
        binary = REPO / "build" / "release" / "vindex-bench"
        if not binary.exists():
            print(f"{binary} not found: run `make release` first", file=sys.stderr)
            return 1
        cmd = [str(binary), "--dataset", a.dataset, "--data-dir", str(a.data_dir), "--k",
               str(a.k), "--threads", str(a.threads), "--runs", str(a.runs), "--warmup",
               str(a.warmup), "--out-dir", str(a.out_dir)]  # fmt: skip
        if a.max_queries:
            cmd += ["--max-queries", str(a.max_queries)]
        return subprocess.call(cmd)

    import producer
    import run_hnswlib
    import timing

    ds = datasets.load(a.dataset, a.data_dir, a.max_queries)
    env = envinfo.collect_env()
    cfg = producer.Config(
        m=a.m,
        ef_construction=a.ef_construction,
        k=a.k,
        runs=a.runs,
        warmup=a.warmup,
        sampling=timing.Sampling(runs=a.runs),
        max_queries=a.max_queries,
    )
    doc = producer.run(run_hnswlib.HnswlibAdapter(), ds, cfg, env=env)
    out = a.out_dir / f"hnswlib-{a.dataset}-{envinfo.date_stamp(env)}-{envinfo.short_sha(env)}.json"
    path = envinfo.write_results(doc, out)
    print(f"{doc['name']}: build {doc['build_seconds']:.2f}s, cpu {env['cpu_model']}")
    for pt in doc["points"]:
        print(
            f"  ef={pt['params']['ef_search']:>4}  recall@{a.k}={pt['recall_at_k']:.4f}  "
            f"QPS={pt['qps']['median']:.0f}  p50={pt['latency_us']['p50']:.1f}us  "
            f"p99={pt['latency_us']['p99']:.1f}us"
        )
    print(f"wrote {path} (single build; use sweep.py for the ADR 0010 comparison)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
