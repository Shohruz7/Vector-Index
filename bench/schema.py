"""Validator for results files (bench/SCHEMA.md, schema v1)."""

from __future__ import annotations

from numbers import Real

SCHEMA_VERSION = 1


class SchemaError(ValueError):
    """A results document does not follow bench/SCHEMA.md."""


def _num(x: object) -> bool:
    return isinstance(x, Real) and not isinstance(x, bool)


def _int(x: object) -> bool:
    return isinstance(x, int) and not isinstance(x, bool)


def problems(doc: object) -> list[str]:
    """Returns every schema violation in doc (empty list = valid)."""
    if not isinstance(doc, dict):
        return ["document is not an object"]
    errs: list[str] = []

    def need(obj: dict, key: str, check, where: str) -> object:
        if key not in obj:
            errs.append(f"{where}.{key}: missing")
            return None
        if not check(obj[key]):
            errs.append(f"{where}.{key}: invalid value {obj[key]!r}")
        return obj[key]

    is_str = lambda x: isinstance(x, str) and x != ""
    is_obj = lambda x: isinstance(x, dict)

    need(doc, "schema_version", lambda x: x == SCHEMA_VERSION, "$")
    need(doc, "name", is_str, "$")
    need(doc, "algorithm", lambda x: x in ("bruteforce", "hnsw"), "$")
    need(doc, "build_seconds", lambda x: x is None or (_num(x) and x >= 0), "$")

    lib = need(doc, "library", is_obj, "$")
    if isinstance(lib, dict):
        need(lib, "name", is_str, "$.library")
        need(lib, "version", is_str, "$.library")

    ds = need(doc, "dataset", is_obj, "$")
    if isinstance(ds, dict):
        need(ds, "name", is_str, "$.dataset")
        for key in ("n_base", "n_queries", "dims"):
            need(ds, key, lambda x: _int(x) and x > 0, "$.dataset")
        need(ds, "metric", lambda x: x in ("l2", "ip", "cosine"), "$.dataset")

    env = need(doc, "env", is_obj, "$")
    if isinstance(env, dict):
        for key in ("git_commit", "cpu_model", "arch", "os", "timestamp_utc"):
            need(env, key, is_str, "$.env")
        need(env, "git_dirty", lambda x: isinstance(x, bool) or x == "unknown", "$.env")

    cfg = need(doc, "config", is_obj, "$")
    if isinstance(cfg, dict):
        for key in ("k", "threads", "runs"):
            need(cfg, key, lambda x: _int(x) and x > 0, "$.config")

    points = need(doc, "points", lambda x: isinstance(x, list) and len(x) > 0, "$")
    for i, p in enumerate(points if isinstance(points, list) else []):
        where = f"$.points[{i}]"
        if not isinstance(p, dict):
            errs.append(f"{where}: not an object")
            continue
        need(p, "params", is_obj, where)
        need(p, "recall_at_k", lambda x: _num(x) and 0 <= x <= 1, where)
        qps = need(p, "qps", is_obj, where)
        if isinstance(qps, dict):
            need(qps, "median", lambda x: _num(x) and x > 0, f"{where}.qps")
            need(
                qps,
                "samples",
                lambda x: isinstance(x, list) and len(x) > 0 and all(_num(v) and v > 0 for v in x),
                f"{where}.qps",
            )
        lat = need(p, "latency_us", lambda x: x is None or isinstance(x, dict), where)
        if isinstance(lat, dict):
            need(lat, "p50", lambda x: _num(x) and x >= 0, f"{where}.latency_us")
            need(lat, "p99", lambda x: _num(x) and x >= 0, f"{where}.latency_us")
    return errs


def validate(doc: object) -> None:
    """Raises SchemaError listing every violation."""
    errs = problems(doc)
    if errs:
        raise SchemaError("; ".join(errs))
