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
        (lambda d: d.__setitem__("schema_version", 3), "schema_version"),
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


# ---- schema v2 (M3): runs and sessions ----

POINT_V2 = {
    "params": {"ef_search": 16},
    "recall_at_k": 0.9,
    "recall_at_k_tie_aware": 0.92,
    "unstable": False,
    "qps": {
        "median": 5.0,
        "samples": [4.0, 5.0, 6.0],
        "spread": 0.4,
        "reruns": 1,
        "earlier_samples": [[1.0, 5.0, 9.0]],
    },
    "latency_us": {"p50": 1.0, "p99": 2.0, "n": 6, "pooled_over_runs": 3},
}

RUN_FIELDS = {
    "name": "vindex-siftsmall-M16-efc200",
    "library": {"name": "vindex", "version": "0.1.0", "build": None, "build_flags": "-O3"},
    "algorithm": "hnsw",
    "distance_kernel": "scalar",
    "config": {
        "k": 10,
        "threads": 1,
        "runs": 3,
        "warmup": 1,
        "min_sample_seconds": 1.0,
        "spread_threshold": 0.1,
        "max_reruns": 2,
        "M": 16,
        "ef_construction": 200,
    },
    "build_seconds": 1.0,
    "build_stats": {"size": 10, "parent_fallbacks": 0},
    "points": [POINT_V2],
}

VALID_RUN = {
    "schema_version": 2,
    "kind": "run",
    **copy.deepcopy(RUN_FIELDS),
    "dataset": copy.deepcopy(VALID["dataset"]),
    "env": copy.deepcopy(VALID["env"]),
}
VALID_RUN["points"][0]["recall_at_k_tie_aware"] = None  # run files leave it to the merge

VALID_SESSION = {
    "schema_version": 2,
    "kind": "session",
    "name": "sweep-siftsmall-smoke",
    "dataset": copy.deepcopy(VALID["dataset"]),
    "env": copy.deepcopy(VALID["env"]),
    "host": {
        "cloud": None,
        "kernel": "25.6.0",
        "governor": "unknown",
        "turbo": "unknown",
        "smt": "unknown",
        "power": "ac",
        "pinning": "none (macOS QoS user-interactive)",
    },
    "config": {"grid": "siftsmall-smoke", "grid_sha256": "ab" * 32, "grid_content": {"k": 10}},
    "session": {
        "id": "s1",
        "started_utc": "2026-12-10T00:00:00Z",
        "finished_utc": "2026-12-10T00:01:00Z",
        "resumes": [],
        "complete": True,
        "stages": {"verify_data_s": 0.1, "units_s": 50.0, "merge_s": None},
        "drift": {
            "threshold": 0.1,
            "start": {"vindex": 100.0},
            "end": {"vindex": 98.0},
            "max_change": 0.02,
            "flagged": False,
        },
    },
    "runs": [copy.deepcopy(RUN_FIELDS)],
}

CLOUD = {
    "provider": "aws",
    "instance_type": "c7i.2xlarge",
    "region": "us-east-1",
    "availability_zone": "us-east-1a",
    "ami_id": "ami-0123",
}


MEMORY = {
    "f32_heap_bytes": 100,
    "f32_file_bytes": 0,
    "code_bytes": 0,
    "link_bytes": 10,
    "resident_bytes": 200,
    "anonymous_bytes": None,
    "file_backed_bytes": None,
    "footprint_bytes": None,
}


def int8_run() -> dict:
    run = copy.deepcopy(VALID_RUN)
    run["config"] |= {"quant": "int8", "rerank_k": [0, 20]}
    run["quantize_seconds"] = 0.5
    run["memory"] = {k: dict(MEMORY) for k in ("f32", "int8", "int8_after_search")}
    run["points"][0]["params"] = {"ef_search": 64, "quant": "int8", "rerank_k": 20}
    run["points"][0]["search_stats"] = {
        "distance_computations": 3.0,
        "visited": 3.0,
        "hops": 1.0,
        "rerank_distances": 20.0,
    }
    return run


@pytest.mark.parametrize(
    ("mutate", "message"),
    [
        (lambda d: d["config"].__setitem__("quant", "int4"), "quant: invalid"),
        (lambda d: d["config"].__setitem__("rerank_k", []), "rerank_k: invalid"),
        (lambda d: d.__setitem__("quantize_seconds", -1), "quantize_seconds: invalid"),
        (lambda d: d["memory"].pop("int8"), "int8: missing"),
        (lambda d: d["memory"]["f32"].__setitem__("code_bytes", -1), "code_bytes: invalid"),
        (lambda d: d["memory"]["f32"].pop("resident_bytes"), "resident_bytes: missing"),
        (lambda d: d["points"][0]["params"].pop("rerank_k"), "rerank_k: missing"),
        (
            lambda d: d["points"][0]["search_stats"].__setitem__("rerank_distances", -1),
            "rerank_distances: invalid",
        ),
    ],
)
def test_int8_violations_are_reported(mutate, message: str) -> None:
    run = int8_run()
    schema.validate(run)
    mutate(run)
    with pytest.raises(ValueError, match=message):
        schema.validate(run)


def extras() -> dict:
    keys = ("schema_version", "env", "host")
    runs = [int8_run(), copy.deepcopy(VALID_RUN)]
    for run in runs:
        run["config"]["build_threads"] = 1
    return {
        **{k: copy.deepcopy(VALID_SESSION[k]) for k in keys},
        "kind": "extras",
        "name": "extras-siftsmall",
        "drift": copy.deepcopy(VALID_SESSION["session"]["drift"]),
        "runs": runs,
    }


@pytest.mark.parametrize(
    ("mutate", "message"),
    [
        (lambda d: d.update(runs=[]), "$.runs"),
        (lambda d: d["runs"][1].pop("build_seconds"), "$.runs[1]: $.build_seconds: missing"),
        (lambda d: d["runs"][1].pop("env"), "$.runs[1]"),
        (lambda d: d["host"].pop("pinning"), "$.host"),
        (lambda d: d.pop("drift"), "$.drift: missing"),
        (lambda d: d["runs"].__setitem__(0, copy.deepcopy(VALID_SESSION)), "expected a run"),
        (lambda d: d["runs"].__setitem__(0, copy.deepcopy(VALID)), "expected a run"),
        (lambda d: d["runs"].__setitem__(0, 7), "expected a run"),
        (lambda d: d["runs"][1]["config"].pop("build_threads"), "build_threads: missing"),
        (lambda d: d["runs"][1]["env"].update(git_commit="b" * 40), "env.git_commit: differs"),
        (lambda d: d["runs"][1]["env"].update(git_dirty=True), "env.git_dirty: differs"),
    ],
)
def test_extras_documents(mutate, message: str) -> None:
    doc = extras()
    schema.validate(doc)
    mutate(doc)
    with pytest.raises(schema.SchemaError) as e:
        schema.validate(doc)
    assert message in str(e.value)


def server() -> dict:
    latency = {"p50": 1.0, "p99": 2.0}
    rate = {"median": 5.0, "samples": [5.0], "spread": 0.0}
    keys = ("schema_version", "env", "host", "dataset")
    return {
        **{k: copy.deepcopy(VALID_SESSION[k]) for k in keys},
        "kind": "server",
        "name": "server-siftsmall",
        "drift": copy.deepcopy(VALID_SESSION["session"]["drift"]),
        "config": {"samples": 1},
        "ceiling": {"64": 9.0},
        "load": {"points_per_second": 5.0, "snapshot_points": 100, "latency_us": latency},
        "writes": [
            {
                "durability": "durable",
                "group_wait_ms": 0,
                "points_per_request": 1,
                "clients": 64,
                "points_per_second": rate,
                "latency_us": latency,
            }
        ],
        "searches": [
            {
                "clients": 64,
                "ef": 64,
                "k": 10,
                "recall_at_k": 0.9,
                "qps": rate,
                "latency_us": latency,
                "index_us_mean": 9.0,
                "client_cpu": 0.5,
            }
        ],
        "recovery": [{"wal_points": 0, "points": 10, "seconds": rate}],
    }


@pytest.mark.parametrize(
    ("mutate", "message"),
    [
        (lambda d: d.update(writes=[]), "$.writes"),
        (lambda d: d.update(searches=[7]), "$.searches"),
        (lambda d: d["searches"][0].update(recall_at_k=1.5), "$.searches[0].recall_at_k"),
        (lambda d: d["searches"][0].update(searches_at_once=0), "$.searches[0].searches_at_once"),
        (lambda d: d["searches"][0].pop("client_cpu"), "$.searches[0].client_cpu: missing"),
        (lambda d: d["writes"][0].update(durability="maybe"), "$.writes[0].durability"),
        (lambda d: d["recovery"][0]["seconds"].update(median=0), "$.recovery[0].seconds.median"),
        (lambda d: d.update(ceiling={}), "$.ceiling"),
        (lambda d: d.pop("drift"), "$.drift: missing"),
        (lambda d: d["load"].pop("latency_us"), "$.load.latency_us: missing"),
    ],
)
def test_server_documents(mutate, message: str) -> None:
    doc = server()
    schema.validate(doc)
    mutate(doc)
    with pytest.raises(schema.SchemaError) as e:
        schema.validate(doc)
    assert message in str(e.value)


def test_valid_v2_documents_pass() -> None:
    schema.validate(VALID_RUN)
    schema.validate(VALID_SESSION)
    # M4 fields are optional; when present they validate (null counters: hnswlib).
    m4 = copy.deepcopy(VALID_SESSION)
    m4["host"]["low_power_mode"] = False
    m4["runs"][0]["variant"] = {"links": "nested", "visited": "generation", "prefetch": "off"}
    m4["runs"][0]["links_bytes"] = 4096
    m4["runs"][0]["peak_rss_bytes"] = None
    m4["runs"][0]["points"][0]["search_stats"] = {
        "distance_computations": 300.5,
        "visited": 290.0,
        "hops": 21.0,
        "hops_per_layer": [20.0, 1.0],
    }
    schema.validate(m4)
    m4["host"]["low_power_mode"] = None
    m4["runs"][0]["points"][0]["search_stats"] = None
    schema.validate(m4)
    with_cloud = copy.deepcopy(VALID_SESSION)
    with_cloud["host"]["cloud"] = dict(CLOUD)
    schema.validate(with_cloud)


@pytest.mark.parametrize(
    ("mutate", "message"),
    [
        (lambda d: d.pop("kind"), r"\$\.kind: missing"),
        (lambda d: d.__setitem__("kind", "other"), r"\$\.kind: invalid"),
        (lambda d: d["library"].__setitem__("build", "native"), "build: invalid"),
        (lambda d: d["config"].pop("min_sample_seconds"), "min_sample_seconds: missing"),
        (lambda d: d["config"].__setitem__("spread_threshold", 0), "spread_threshold: invalid"),
        (lambda d: d["points"][0].pop("unstable"), "unstable: missing"),
        (lambda d: d["points"][0].__setitem__("recall_at_k_tie_aware", 1.2), "tie_aware: invalid"),
        (lambda d: d["points"][0]["qps"].__setitem__("reruns", 2), "one list per rerun"),
        (lambda d: d["points"][0]["qps"].__setitem__("earlier_samples", [[]]), "earlier_samples"),
        (lambda d: d["points"][0]["qps"].__setitem__("spread", -1), "spread: invalid"),
        (lambda d: d.pop("env"), r"\$\.env: missing"),
        (lambda d: d.__setitem__("variant", {"links": "flat"}), "visited: missing"),
        (
            lambda d: d.__setitem__(
                "variant", {"links": "tree", "visited": "generation", "prefetch": "off"}
            ),
            "links: invalid",
        ),
        (lambda d: d.__setitem__("links_bytes", -1), "links_bytes: invalid"),
        (lambda d: d.__setitem__("peak_rss_bytes", 1.5), "peak_rss_bytes: invalid"),
        (
            lambda d: d["points"][0].__setitem__("search_stats", {"hops": 1.0, "visited": None}),
            "distance_computations: missing",
        ),
        (
            lambda d: d["points"][0].__setitem__(
                "search_stats", {"distance_computations": 1.0, "hops": -1.0, "visited": None}
            ),
            "hops: invalid",
        ),
    ],
)
def test_v2_run_violations_are_reported(mutate, message: str) -> None:
    doc = copy.deepcopy(VALID_RUN)
    mutate(doc)
    with pytest.raises(schema.SchemaError, match=message):
        schema.validate(doc)


@pytest.mark.parametrize(
    ("mutate", "message"),
    [
        (lambda d: d["host"].pop("power"), "power: missing"),
        (lambda d: d["host"].__setitem__("cloud", {"provider": "aws"}), "instance_type: missing"),
        (lambda d: d["session"]["drift"].pop("flagged"), "flagged: missing"),
        (lambda d: d["session"]["drift"]["end"].__setitem__("vindex", 0), "end: invalid"),
        (lambda d: d["session"]["stages"].__setitem__("units_s", -1), "stages: invalid"),
        (lambda d: d["config"].pop("grid_sha256"), "grid_sha256: missing"),
        (lambda d: d["runs"].clear(), r"\$\.runs: invalid"),
        (
            lambda d: d["runs"][0]["points"][0].__setitem__("recall_at_k_tie_aware", None),
            "must be set",
        ),
        (lambda d: d.__setitem__("schema_version", 0), "supported"),
        (lambda d: d["host"].__setitem__("low_power_mode", "on"), "low_power_mode: invalid"),
    ],
)
def test_v2_session_violations_are_reported(mutate, message: str) -> None:
    doc = copy.deepcopy(VALID_SESSION)
    mutate(doc)
    with pytest.raises(schema.SchemaError, match=message):
        schema.validate(doc)


OPEN = {
    "mode": "mmap",
    "file_bytes": 100,
    "seconds": 0.1,
    "pages": {"major_faults": 0, "blocks_read": 0},
    "first_result_seconds": 0.2,
    "first_queries": {
        "n": 2,
        "ef_search": 64,
        "rerank_k": 0,
        "seconds": 0.1,
        "pages": {"major_faults": 3, "blocks_read": 0},
    },
    "memory": {},
}


@pytest.mark.parametrize(
    ("mutate", "message"),
    [
        (lambda o: None, None),
        (lambda o: o.__setitem__("mode", "copy"), r"open\.mode: invalid"),
        (lambda o: o.__setitem__("seconds", 0), r"open\.seconds: invalid"),
        (lambda o: o.pop("pages"), r"open\.pages: missing"),
        (lambda o: o["first_queries"].pop("pages"), r"first_queries\.pages: missing"),
        (lambda o: o["pages"].pop("major_faults"), r"pages\.major_faults: missing"),
    ],
)
def test_open_fields_are_checked(mutate, message: str | None) -> None:
    doc = copy.deepcopy(VALID_RUN) | {"open": copy.deepcopy(OPEN)}
    mutate(doc["open"])
    if message is None:
        schema.validate(doc)
        return
    with pytest.raises(schema.SchemaError, match=message):
        schema.validate(doc)


def test_saved_sizes_are_checked() -> None:
    doc = copy.deepcopy(VALID_RUN) | {"saved": {"f32": {"seconds": 1.0, "file_bytes": 5}}}
    schema.validate(doc)
    doc["saved"]["f32"]["file_bytes"] = 0
    with pytest.raises(schema.SchemaError, match="file_bytes: invalid"):
        schema.validate(doc)
