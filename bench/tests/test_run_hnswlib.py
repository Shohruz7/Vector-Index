from __future__ import annotations

import json
from pathlib import Path

import datasets
import envinfo
import run_hnswlib
import schema


def test_run_produces_valid_results(tiny_siftsmall: Path, tmp_path: Path) -> None:
    ds = datasets.load("siftsmall", tiny_siftsmall)
    doc = run_hnswlib.run(ds, m=8, ef_construction=50, efs=(10, 64), runs=2, warmup=0)
    schema.validate(doc)
    assert doc["library"]["name"] == "hnswlib"
    assert doc["config"]["threads"] == 1
    assert [p["params"]["ef_search"] for p in doc["points"]] == [10, 64]
    assert doc["points"][1]["recall_at_k"] >= 0.95  # 500 points, ef=64: near exact
    assert all(len(p["qps"]["samples"]) == 2 for p in doc["points"])
    assert doc["points"][0]["latency_us"]["n"] == 2 * 20

    out = run_hnswlib.default_output_path(tmp_path, "siftsmall", doc["env"])
    first = envinfo.write_results(doc, out)
    second = envinfo.write_results(doc, out)
    assert first == out and second.name.endswith("-r2.json")
    assert json.loads(first.read_text()) == doc


def test_env_has_core_fields() -> None:
    env = envinfo.collect_env()
    for key in ("git_commit", "git_dirty", "cpu_model", "arch", "os", "timestamp_utc"):
        assert key in env
    assert env["cpu_model"] != ""
