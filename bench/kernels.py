"""Distance kernel micro-benchmarks (M5): runs vindex-bench-kernels and writes
bench/results/kernels-<date>-<sha>.json with the environment and every raw repetition.

    make bench-kernels

Builds the release binary itself, so the recorded commit is what was measured.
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
import schema

BINARY = "vindex-bench-kernels"
UNSTABLE_SPREAD = 0.10  # ADR 0010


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
            "unstable": (max(ns) - min(ns)) / median > UNSTABLE_SPREAD,
            "samples_ns": ns,
        }
        for name, ns in samples.items()
    }


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--repetitions", type=int, default=9)
    p.add_argument("--min-time", type=float, default=0.05, help="seconds per repetition")
    p.add_argument("--out-dir", type=Path, default=envinfo.REPO / "bench/results")
    a = p.parse_args()

    subprocess.run(["cmake", "--preset", "release"], cwd=envinfo.REPO, check=True,
                   stdout=subprocess.DEVNULL)  # fmt: skip
    subprocess.run(["cmake", "--build", "--preset", "release", "--target", BINARY],
                   cwd=envinfo.REPO, check=True, stdout=subprocess.DEVNULL)  # fmt: skip
    env = envinfo.collect_env(packages=())
    with tempfile.TemporaryDirectory() as tmp:
        out = Path(tmp) / "raw.json"
        # Random interleaving spreads slow periods of the machine over all kernels.
        subprocess.run(
            [str(envinfo.REPO / "build/release" / BINARY), f"--benchmark_repetitions={a.repetitions}",
             f"--benchmark_min_time={a.min_time}s", "--benchmark_enable_random_interleaving=true",
             f"--benchmark_out={out}", "--benchmark_out_format=json"],
            check=True, stdout=subprocess.DEVNULL,
        )  # fmt: skip
        raw = json.loads(out.read_text())
    for key in ("pinning", "compiler", "build_type", "sanitizers"):  # known only to the binary
        env[key] = raw["context"][key]
    doc = {
        "schema_version": 2,
        "kind": "kernels",
        "distance_kernel": raw["context"]["distance_kernel"],
        "env": env,
        "host": envinfo.host_info(env["pinning"]),  # power source, Low Power Mode, governor
        "config": {"repetitions": a.repetitions, "min_time_seconds": a.min_time, "threads": 1},
        "results": summarise(raw),
    }
    schema.validate(doc)
    name = f"kernels-{envinfo.date_stamp(env)}-{envinfo.short_sha(env)}.json"
    path = envinfo.write_results(doc, a.out_dir / name)
    for key, r in doc["results"].items():
        print(f"{key:28} {r['median_ns']:8.2f} ns  (spread {r['spread']:.1%})")
    if unstable := sum(r["unstable"] for r in doc["results"].values()):
        print(
            f"UNSTABLE: {unstable} results spread over {UNSTABLE_SPREAD:.0%}; use a quiet machine"
        )
    print(path)
    return 0


if __name__ == "__main__":
    sys.exit(main())
