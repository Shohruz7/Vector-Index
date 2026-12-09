from __future__ import annotations

import copy
import json
from pathlib import Path

import pytest

import schema

RESULTS = Path(__file__).resolve().parent.parent / "results"

VALID = {
    "schema_version": 1,
    "name": "x-siftsmall",
    "library": {"name": "x", "version": "1"},
    "algorithm": "hnsw",
    "dataset": {"name": "siftsmall", "n_base": 10, "n_queries": 2, "dims": 4, "metric": "l2"},
    "env": {
        "git_commit": "abc",
        "git_dirty": False,
        "cpu_model": "cpu",
        "arch": "arm64",
        "os": "Darwin",
        "timestamp_utc": "2026-12-08T00:00:00Z",
    },
    "config": {"k": 10, "threads": 1, "runs": 3},
    "build_seconds": None,
    "points": [
        {
            "params": {},
            "recall_at_k": 1.0,
            "qps": {"median": 5.0, "samples": [4.0, 5.0, 6.0]},
            "latency_us": None,
        }
    ],
}


def test_valid_document_passes() -> None:
    schema.validate(VALID)


@pytest.mark.parametrize(
    ("mutate", "message"),
    [
        (lambda d: d.pop("env"), r"\$\.env: missing"),
        (lambda d: d["env"].pop("cpu_model"), "cpu_model: missing"),
        (lambda d: d["points"].clear(), r"\$\.points: invalid"),
        (lambda d: d["points"][0].__setitem__("recall_at_k", 1.5), "recall_at_k: invalid"),
        (lambda d: d["config"].__setitem__("threads", 0), "threads: invalid"),
        (lambda d: d.__setitem__("schema_version", 2), "schema_version"),
        (lambda d: d["points"][0]["qps"].__setitem__("samples", []), "samples: invalid"),
    ],
)
def test_violations_are_reported(mutate, message: str) -> None:
    doc = copy.deepcopy(VALID)
    mutate(doc)
    with pytest.raises(schema.SchemaError, match=message):
        schema.validate(doc)


@pytest.mark.parametrize("path", sorted(RESULTS.glob("*.json")), ids=lambda p: p.name)
def test_committed_results_files_follow_the_schema(path: Path) -> None:
    schema.validate(json.loads(path.read_text()))
