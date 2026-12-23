"""Distance kernel micro-benchmarks (M5): runs vindex-bench-kernels and writes
bench/results/kernels-<date>-<sha>.json with the environment and every raw repetition.

    make bench-kernels            # builds the release binary first
    uv run python kernels.py --repetitions 9
"""

from __future__ import annotations

import argparse
import json
import statistics
import subprocess
import sys
import tempfile
from collections import defaultdict
from pathlib import Path

import envinfo


def summarise(raw: dict) -> dict[str, dict]:
    """Google Benchmark JSON → {"l2_sq/neon/128": {median ns, spread, samples}}."""
    samples: dict[str, list[float]] = defaultdict(list)
    for b in raw["benchmarks"]:
        if b.get("error_occurred"):
            raise ValueError(f"{b['name']}: {b.get('error_message')}")
        if b["run_type"] == "iteration":
            if b["time_unit"] != "ns":
                raise ValueError(f"{b['name']}: expected ns, got {b['time_unit']}")
            samples[b["run_name"]].append(b["cpu_time"])
    if not samples:
        raise ValueError("no benchmark results")
    return {
        name: {
            "median_ns": (median := statistics.median(ns)),
            "spread": (max(ns) - min(ns)) / median,
            "samples_ns": ns,
        }
        for name, ns in samples.items()
    }


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--binary", type=Path,
                   default=envinfo.REPO / "build/release/vindex-bench-kernels")  # fmt: skip
    p.add_argument("--repetitions", type=int, default=9)
    p.add_argument("--min-time", type=float, default=0.05, help="seconds per repetition")
    p.add_argument("--out-dir", type=Path, default=envinfo.REPO / "bench/results")
    a = p.parse_args()

    env = envinfo.collect_env(packages=())
    with tempfile.TemporaryDirectory() as tmp:
        out = Path(tmp) / "raw.json"
        # Random interleaving spreads slow periods of the machine over all kernels.
        subprocess.run(
            [str(a.binary), f"--benchmark_repetitions={a.repetitions}",
             f"--benchmark_min_time={a.min_time}s", "--benchmark_enable_random_interleaving=true",
             f"--benchmark_out={out}", "--benchmark_out_format=json"],
            check=True, stdout=subprocess.DEVNULL,
        )  # fmt: skip
        raw = json.loads(out.read_text())
    for key in ("pinning", "compiler", "build_type"):  # known only to the binary
        env[key] = raw["context"][key]
    doc = {
        "kind": "kernel-microbenchmark",
        "distance_kernel": raw["context"]["distance_kernel"],
        "env": env,
        "config": {"repetitions": a.repetitions, "min_time_seconds": a.min_time, "threads": 1},
        "results": summarise(raw),
    }
    name = f"kernels-{envinfo.date_stamp(env)}-{envinfo.short_sha(env)}.json"
    path = envinfo.write_results(doc, a.out_dir / name)
    for key, r in doc["results"].items():
        print(f"{key:28} {r['median_ns']:8.2f} ns  (spread {r['spread']:.1%})")
    print(path)
    return 0


if __name__ == "__main__":
    sys.exit(main())
