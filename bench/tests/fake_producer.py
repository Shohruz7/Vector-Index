"""Stands in for a producer in sweep tests: perfect ids (the ground truth), fixed QPS."""

from __future__ import annotations

import argparse
import json
import os
import sys
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
import datasets
import envinfo

p = argparse.ArgumentParser()
for flag in ("--dataset", "--data-dir", "--ef-search", "--ids-dir", "--out", "--m",
             "--ef-construction", "--k", "--runs"):  # fmt: skip
    p.add_argument(flag, required=True)
p.add_argument("--variant", default=None)
a, _ = p.parse_known_args()
if os.environ.get("FAKE_FAIL") == f"M{a.m}":
    sys.exit(7)
ds = datasets.load(a.dataset, Path(a.data_dir))
k, efs = int(a.k), [int(x) for x in a.ef_search.split(",")]
qps = float(os.environ.get("FAKE_QPS", "100"))
Path(a.ids_dir).mkdir(parents=True, exist_ok=True)
points = []
for ef in efs:
    ids = ds.groundtruth[:, :k].astype(np.uint64)
    if a.variant is not None and os.environ.get("FAKE_DIFFER") == a.variant and ef == efs[-1]:
        ids = ids[:, ::-1].copy()  # same set, different order: still a different result
    np.save(Path(a.ids_dir) / f"ids_ef{ef}.npy", ids)
    points.append({
        "params": {"ef_search": ef}, "recall_at_k": float(os.environ.get("FAKE_RECALL", "1.0")),
        "recall_at_k_tie_aware": None, "unstable": False,
        "qps": {"median": qps, "samples": [qps] * int(a.runs), "spread": 0.0, "reruns": 0,
                "earlier_samples": []},
        "latency_us": None,
    })  # fmt: skip
doc = {
    "schema_version": 2, "kind": "run", "name": f"fake-M{a.m}", "algorithm": "hnsw",
    "library": {"name": "fake", "version": "0", "build": None, "build_flags": None},
    "distance_kernel": os.environ.get(
        "FAKE_KERNEL", "scalar" if os.environ.get("VINDEX_FORCE_SCALAR") == "1"
        else os.environ.get("VINDEX_KERNEL", "avx512")),
    "dataset": {"name": ds.name, "n_base": len(ds.base), "n_queries": len(ds.queries),
                "dims": ds.base.shape[1], "metric": ds.metric},
    "env": envinfo.collect_env(packages=()),
    "config": {"k": k, "threads": 1, "runs": int(a.runs), "warmup": 0, "min_sample_seconds": 0.0,
               "spread_threshold": 0.1, "max_reruns": 2, "M": int(a.m),
               "ef_construction": int(a.ef_construction)},
    "build_seconds": 0.0, "build_stats": None, "points": points,
}  # fmt: skip
if a.variant is not None:
    doc["variant"] = dict(item.split("=") for item in a.variant.split(","))
Path(a.out).write_text(json.dumps(doc))
