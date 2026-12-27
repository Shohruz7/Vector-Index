"""Validator for results files (bench/SCHEMA.md): schema v1 (M1) and v2 (M3: runs and sessions)."""

from __future__ import annotations

from numbers import Real

SCHEMA_VERSION = 2  # what new producers write; v1 files stay valid
SUPPORTED_VERSIONS = (1, 2)
KINDS = ("run", "session", "kernels", "extras", "startup", "server")


class SchemaError(ValueError):
    """A results document does not follow bench/SCHEMA.md."""


def _num(x: object) -> bool:
    return isinstance(x, Real) and not isinstance(x, bool)


def _int(x: object) -> bool:
    return isinstance(x, int) and not isinstance(x, bool)


def _str(x: object) -> bool:
    return isinstance(x, str) and x != ""


def _obj(x: object) -> bool:
    return isinstance(x, dict)


def _fraction(x: object) -> bool:
    return _num(x) and 0 <= x <= 1


def _positive_list(x: object) -> bool:
    return isinstance(x, list) and len(x) > 0 and all(_num(v) and v > 0 for v in x)


class _Checker:
    def __init__(self) -> None:
        self.errs: list[str] = []

    def need(self, obj: dict, key: str, check, where: str) -> object:
        if key not in obj:
            self.errs.append(f"{where}.{key}: missing")
            return None
        if not check(obj[key]):
            self.errs.append(f"{where}.{key}: invalid value {obj[key]!r}")
        return obj[key]

    def dataset(self, doc: dict, where: str) -> None:
        ds = self.need(doc, "dataset", _obj, where)
        if isinstance(ds, dict):
            self.need(ds, "name", _str, f"{where}.dataset")
            for key in ("n_base", "n_queries", "dims"):
                self.need(ds, key, lambda x: _int(x) and x > 0, f"{where}.dataset")
            self.need(ds, "metric", lambda x: x in ("l2", "ip", "cosine"), f"{where}.dataset")

    def env(self, doc: dict, where: str) -> None:
        env = self.need(doc, "env", _obj, where)
        if isinstance(env, dict):
            for key in ("git_commit", "cpu_model", "arch", "os", "timestamp_utc"):
                self.need(env, key, _str, f"{where}.env")
            self.need(
                env, "git_dirty", lambda x: isinstance(x, bool) or x == "unknown", f"{where}.env"
            )

    def latency(self, p: dict, where: str) -> None:
        lat = self.need(p, "latency_us", lambda x: x is None or _obj(x), where)
        if isinstance(lat, dict):
            self.need(lat, "p50", lambda x: _num(x) and x >= 0, f"{where}.latency_us")
            self.need(lat, "p99", lambda x: _num(x) and x >= 0, f"{where}.latency_us")


def _problems_v1(doc: dict) -> list[str]:
    c = _Checker()
    c.need(doc, "name", _str, "$")
    c.need(doc, "algorithm", lambda x: x in ("bruteforce", "hnsw"), "$")
    c.need(doc, "build_seconds", lambda x: x is None or (_num(x) and x >= 0), "$")
    lib = c.need(doc, "library", _obj, "$")
    if isinstance(lib, dict):
        c.need(lib, "name", _str, "$.library")
        c.need(lib, "version", _str, "$.library")
    c.dataset(doc, "$")
    c.env(doc, "$")
    cfg = c.need(doc, "config", _obj, "$")
    if isinstance(cfg, dict):
        for key in ("k", "threads", "runs"):
            c.need(cfg, key, lambda x: _int(x) and x > 0, "$.config")
    points = c.need(doc, "points", lambda x: isinstance(x, list) and len(x) > 0, "$")
    for i, p in enumerate(points if isinstance(points, list) else []):
        where = f"$.points[{i}]"
        if not isinstance(p, dict):
            c.errs.append(f"{where}: not an object")
            continue
        c.need(p, "params", _obj, where)
        c.need(p, "recall_at_k", _fraction, where)
        qps = c.need(p, "qps", _obj, where)
        if isinstance(qps, dict):
            c.need(qps, "median", lambda x: _num(x) and x > 0, f"{where}.qps")
            c.need(qps, "samples", _positive_list, f"{where}.qps")
        c.latency(p, where)
    return c.errs


def _saved_problems(c: _Checker, run: dict, where: str) -> None:
    """M8 (optional, checked when present): --save-index and --open-index."""
    if "saved" in run:
        saved = c.need(run, "saved", lambda x: _obj(x) and "f32" in x, where)
        for name, s in saved.items() if isinstance(saved, dict) else ():
            sw = f"{where}.saved.{name}"
            if not isinstance(s, dict):
                c.errs.append(f"{sw}: expected an object")
                continue
            c.need(s, "seconds", lambda x: _num(x) and x > 0, sw)
            c.need(s, "file_bytes", lambda x: _int(x) and x > 0, sw)
    if "open" not in run:
        return
    o = c.need(run, "open", _obj, where)
    if not isinstance(o, dict):
        return
    ow = f"{where}.open"
    c.need(o, "mode", lambda x: x in ("load", "mmap"), ow)
    c.need(o, "file_bytes", lambda x: _int(x) and x > 0, ow)
    for key in ("seconds", "first_result_seconds"):
        c.need(o, key, lambda x: _num(x) and x > 0, ow)
    c.need(o, "memory", _obj, ow)
    first = c.need(o, "first_queries", _obj, ow)
    if isinstance(first, dict):
        c.need(first, "n", lambda x: _int(x) and x > 0, f"{ow}.first_queries")
        c.need(first, "seconds", lambda x: _num(x) and x > 0, f"{ow}.first_queries")
    for part, pw in ((o, ow), (first, f"{ow}.first_queries")):
        if isinstance(part, dict):
            pages = c.need(part, "pages", _obj, pw)
            for key in ("major_faults", "blocks_read") if isinstance(pages, dict) else ():
                c.need(pages, key, lambda x: _int(x) and x >= 0, f"{pw}.pages")


def _run_problems(c: _Checker, run: dict, where: str, *, in_session: bool) -> None:
    """One (library, build configuration) run: a v2 "run" file, or an entry of session.runs."""
    c.need(run, "name", _str, where)
    c.need(run, "algorithm", lambda x: x in ("bruteforce", "hnsw"), where)
    c.need(run, "build_seconds", lambda x: x is None or (_num(x) and x >= 0), where)
    c.need(run, "build_stats", lambda x: x is None or _obj(x), where)
    lib = c.need(run, "library", _obj, where)
    if isinstance(lib, dict):
        c.need(lib, "name", _str, f"{where}.library")
        c.need(lib, "version", _str, f"{where}.library")
        c.need(lib, "build", lambda x: x in (None, "shipped", "portable"), f"{where}.library")
        c.need(lib, "build_flags", lambda x: x is None or isinstance(x, str), f"{where}.library")
    if not in_session:  # a session states dataset and env once, at the top
        c.dataset(run, where)
        c.env(run, where)
    c.need(run, "distance_kernel", lambda x: x is None or _str(x), where)
    # M4 (optional, checked when present): vindex variant, link-store bytes, peak RSS.
    if "variant" in run:
        variant = c.need(run, "variant", lambda x: x is None or _obj(x), where)
        if isinstance(variant, dict):
            allowed = {
                "links": ("flat", "nested"),
                "visited": ("generation", "unordered", "bitset"),
                "prefetch": ("off", "next", "all"),
            }
            for key, values in allowed.items():
                c.need(variant, key, lambda x, v=values: x in v, f"{where}.variant")
    for key in ("links_bytes", "peak_rss_bytes"):
        if key in run:
            c.need(run, key, lambda x: x is None or (_int(x) and x >= 0), where)
    # M7 (optional, checked when present): int8 runs.
    if "quantize_seconds" in run:
        c.need(run, "quantize_seconds", lambda x: _num(x) and x >= 0, where)
    if "memory" in run:
        memory = c.need(run, "memory", _obj, where)
        if isinstance(memory, dict):
            for stage in ("f32", "int8", "int8_after_search"):
                at = c.need(memory, stage, _obj, f"{where}.memory")
                if not isinstance(at, dict):
                    continue
                sw = f"{where}.memory.{stage}"
                for key in ("f32_heap_bytes", "f32_file_bytes", "code_bytes", "link_bytes"):
                    c.need(at, key, lambda x: _int(x) and x >= 0, sw)
                for key in (
                    "resident_bytes",
                    "anonymous_bytes",
                    "file_backed_bytes",
                    "footprint_bytes",
                ):
                    c.need(at, key, lambda x: x is None or (_int(x) and x >= 0), sw)
    _saved_problems(c, run, where)
    cfg = c.need(run, "config", _obj, where)
    if isinstance(cfg, dict):
        if "quant" in cfg:
            c.need(cfg, "quant", lambda x: x == "int8", f"{where}.config")
            c.need(
                cfg,
                "rerank_k",
                lambda x: isinstance(x, list) and len(x) > 0 and all(_int(v) and v >= 0 for v in x),
                f"{where}.config",
            )
        for key in ("k", "threads", "runs"):
            c.need(cfg, key, lambda x: _int(x) and x > 0, f"{where}.config")
        c.need(cfg, "warmup", lambda x: _int(x) and x >= 0, f"{where}.config")
        c.need(cfg, "min_sample_seconds", lambda x: _num(x) and x >= 0, f"{where}.config")
        c.need(cfg, "spread_threshold", lambda x: _num(x) and x > 0, f"{where}.config")
        c.need(cfg, "max_reruns", lambda x: _int(x) and x >= 0, f"{where}.config")
    points = c.need(run, "points", lambda x: isinstance(x, list) and len(x) > 0, where)
    for i, p in enumerate(points if isinstance(points, list) else []):
        pw = f"{where}.points[{i}]"
        if not isinstance(p, dict):
            c.errs.append(f"{pw}: not an object")
            continue
        params = c.need(p, "params", _obj, pw)
        if isinstance(params, dict) and "quant" in params:  # M7
            c.need(params, "quant", lambda x: x == "int8", f"{pw}.params")
            c.need(params, "rerank_k", lambda x: _int(x) and x >= 0, f"{pw}.params")
        c.need(p, "recall_at_k", _fraction, pw)
        # Run files leave it null; the sweep fills it in when it merges them into a session.
        tie = c.need(p, "recall_at_k_tie_aware", lambda x: x is None or _fraction(x), pw)
        if in_session and tie is None and "recall_at_k_tie_aware" in p:
            c.errs.append(f"{pw}.recall_at_k_tie_aware: must be set in a session")
        c.need(p, "unstable", lambda x: isinstance(x, bool), pw)
        qps = c.need(p, "qps", _obj, pw)
        if isinstance(qps, dict):
            c.need(qps, "median", lambda x: _num(x) and x > 0, f"{pw}.qps")
            c.need(qps, "samples", _positive_list, f"{pw}.qps")
            c.need(qps, "spread", lambda x: _num(x) and x >= 0, f"{pw}.qps")
            c.need(qps, "reruns", lambda x: _int(x) and x >= 0, f"{pw}.qps")
            c.need(
                qps,
                "earlier_samples",
                lambda x: isinstance(x, list) and all(_positive_list(s) for s in x),
                f"{pw}.qps",
            )
            reruns, earlier = qps.get("reruns"), qps.get("earlier_samples")
            if _int(reruns) and isinstance(earlier, list) and len(earlier) != reruns:
                c.errs.append(f"{pw}.qps: earlier_samples must hold one list per rerun")
        c.latency(p, pw)
        if "search_stats" in p:  # M4: mean per-query work; null when the library can't report it
            st = c.need(p, "search_stats", lambda x: x is None or _obj(x), pw)
            if isinstance(st, dict):
                for key in ("distance_computations", "hops"):
                    c.need(st, key, lambda x: _num(x) and x >= 0, f"{pw}.search_stats")
                c.need(
                    st, "visited", lambda x: x is None or (_num(x) and x >= 0), f"{pw}.search_stats"
                )
                if "rerank_distances" in st:
                    c.need(
                        st, "rerank_distances", lambda x: _num(x) and x >= 0, f"{pw}.search_stats"
                    )
                if "hops_per_layer" in st:
                    c.need(
                        st,
                        "hops_per_layer",
                        lambda x: isinstance(x, list) and all(_num(v) and v >= 0 for v in x),
                        f"{pw}.search_stats",
                    )


def _host_problems(c: _Checker, doc: dict) -> None:
    host = c.need(doc, "host", _obj, "$")
    if isinstance(host, dict):
        cloud = c.need(host, "cloud", lambda x: x is None or _obj(x), "$.host")
        if isinstance(cloud, dict):
            for key in ("provider", "instance_type", "region", "availability_zone", "ami_id"):
                c.need(cloud, key, _str, "$.host.cloud")
        for key in ("kernel", "governor", "turbo", "smt", "power", "pinning"):
            c.need(host, key, _str, "$.host")
        if "low_power_mode" in host:  # M4; absent in older sessions (not recorded)
            c.need(host, "low_power_mode", lambda x: x is None or isinstance(x, bool), "$.host")


def _drift_problems(c: _Checker, parent: dict, where: str) -> None:
    drift = c.need(parent, "drift", _obj, where)
    if isinstance(drift, dict):
        c.need(drift, "threshold", lambda x: _num(x) and x > 0, f"{where}.drift")
        for key in ("start", "end"):
            c.need(
                drift,
                key,
                lambda x: _obj(x) and all(_num(v) and v > 0 for v in x.values()),
                f"{where}.drift",
            )
        c.need(drift, "max_change", lambda x: x is None or (_num(x) and x >= 0), f"{where}.drift")
        c.need(drift, "flagged", lambda x: isinstance(x, bool), f"{where}.drift")


def _extras_problems(c: _Checker, doc: dict) -> None:
    """int8 and build scaling (M12b, bench/extras.py): whole "run" documents of one session."""
    c.need(doc, "name", _str, "$")
    c.env(doc, "$")
    _host_problems(c, doc)
    _drift_problems(c, doc, "$")
    runs = c.need(doc, "runs", lambda x: isinstance(x, list) and len(x) > 0, "$")
    for i, run in enumerate(runs if isinstance(runs, list) else []):
        where = f"$.runs[{i}]"
        if not _obj(run) or run.get("kind") != "run":
            c.errs.append(f"{where}: expected a run document")
            continue
        c.errs += [f"{where}: {e}" for e in problems(run)]
        cfg, env = run.get("config"), run.get("env")
        if _obj(cfg):
            c.need(cfg, "build_threads", lambda x: _int(x) and x >= 1, f"{where}.config")
        _same_commit(c, doc, env, where)


def _same_commit(c: _Checker, doc: dict, env: object, where: str) -> None:
    if _obj(env) and _obj(doc.get("env")):
        for key in ("git_commit", "git_dirty"):
            if env.get(key) != doc["env"].get(key):
                c.errs.append(f"{where}.env.{key}: differs from $.env.{key}")


def _startup_problems(c: _Checker, doc: dict) -> None:
    """Opening a saved index (M8, bench/startup.py): one build, then a process per sample."""
    c.need(doc, "name", _str, "$")
    c.env(doc, "$")
    _host_problems(c, doc)
    build = c.need(doc, "build", _obj, "$")
    if isinstance(build, dict):
        c.errs += [f"$.build: {e}" for e in problems(build)]
        c.need(build, "saved", _obj, "$.build")
        _same_commit(c, doc, build.get("env"), "$.build")
    runs = c.need(doc, "runs", lambda x: isinstance(x, list) and len(x) > 0, "$")
    for i, run in enumerate(runs if isinstance(runs, list) else []):
        where = f"$.runs[{i}]"
        if not _obj(run) or run.get("kind") != "run" or not _obj(run.get("open")):
            c.errs.append(f"{where}: expected a run document with open")
            continue
        c.errs += [f"{where}: {e}" for e in problems(run)]
        c.need(run["open"], "cache", lambda x: x in ("cold", "warm"), f"{where}.open")
        _same_commit(c, doc, run.get("env"), where)


def _server_problems(c: _Checker, doc: dict) -> None:
    """The HTTP server (M11b, bench/server.py)."""
    positive = lambda x: _num(x) and x > 0
    c.need(doc, "name", _str, "$")
    c.dataset(doc, "$")
    c.env(doc, "$")
    _host_problems(c, doc)
    _drift_problems(c, doc, "$")
    c.need(doc, "config", _obj, "$")
    c.need(doc, "ceiling", lambda x: _obj(x) and x and all(map(positive, x.values())), "$")
    load = c.need(doc, "load", _obj, "$")
    if isinstance(load, dict):
        c.need(load, "points_per_second", positive, "$.load")
        c.need(load, "snapshot_points", positive, "$.load")
        c.latency(load, "$.load")

    def rows(key: str) -> list[tuple[str, dict]]:
        found = c.need(
            doc,
            key,
            lambda x: isinstance(x, list) and x and all(isinstance(r, dict) for r in x),
            "$",
        )
        return [
            (f"$.{key}[{i}]", r)
            for i, r in enumerate(found if isinstance(found, list) else [])
            if isinstance(r, dict)
        ]

    def sampled(row: dict, key: str, where: str) -> None:
        value = c.need(row, key, _obj, where)
        if isinstance(value, dict):
            c.need(value, "median", positive, f"{where}.{key}")
            c.need(value, "samples", _positive_list, f"{where}.{key}")

    for where, row in rows("writes"):
        c.need(row, "durability", lambda x: x in ("durable", "fast"), where)
        c.need(row, "group_wait_ms", lambda x: _int(x) and x >= 0, where)
        for key in ("points_per_request", "clients"):
            c.need(row, key, lambda x: _int(x) and x > 0, where)
        sampled(row, "points_per_second", where)
        c.latency(row, where)
    for where, row in rows("searches"):
        for key in ("clients", "ef", "k"):
            c.need(row, key, lambda x: _int(x) and x > 0, where)
        if "searches_at_once" in row:  # not in the first two files
            c.need(row, "searches_at_once", lambda x: _int(x) and x > 0, where)
        c.need(row, "recall_at_k", _fraction, where)
        for key in ("index_us_mean", "client_cpu"):
            c.need(row, key, positive, where)
        sampled(row, "qps", where)
        c.latency(row, where)
    for where, row in rows("recovery"):
        c.need(row, "wal_points", lambda x: _int(x) and x >= 0, where)
        c.need(row, "points", lambda x: _int(x) and x > 0, where)
        sampled(row, "seconds", where)


def _session_problems(c: _Checker, doc: dict) -> None:
    c.need(doc, "name", _str, "$")
    c.dataset(doc, "$")
    c.env(doc, "$")
    _host_problems(c, doc)
    cfg = c.need(doc, "config", _obj, "$")
    if isinstance(cfg, dict):
        c.need(cfg, "grid", _str, "$.config")
        c.need(cfg, "grid_sha256", _str, "$.config")
        c.need(cfg, "grid_content", _obj, "$.config")
    ses = c.need(doc, "session", _obj, "$")
    if isinstance(ses, dict):
        c.need(ses, "id", _str, "$.session")
        c.need(ses, "started_utc", _str, "$.session")
        c.need(ses, "finished_utc", lambda x: x is None or _str(x), "$.session")
        c.need(ses, "resumes", lambda x: isinstance(x, list), "$.session")
        c.need(ses, "complete", lambda x: isinstance(x, bool), "$.session")
        c.need(
            ses,
            "stages",
            lambda x: _obj(x) and all(v is None or (_num(v) and v >= 0) for v in x.values()),
            "$.session",
        )
        _drift_problems(c, ses, "$.session")
    runs = c.need(doc, "runs", lambda x: isinstance(x, list) and len(x) > 0, "$")
    for i, run in enumerate(runs if isinstance(runs, list) else []):
        if not isinstance(run, dict):
            c.errs.append(f"$.runs[{i}]: not an object")
            continue
        _run_problems(c, run, f"$.runs[{i}]", in_session=True)


def _kernels_problems(c: _Checker, doc: dict) -> None:
    """Distance kernel micro-benchmarks (M5, bench/kernels.py)."""
    c.env(doc, "$")
    c.need(doc, "host", _obj, "$")
    c.need(doc, "distance_kernel", _str, "$")
    c.need(doc, "config", _obj, "$")
    results = c.need(doc, "results", lambda x: _obj(x) and bool(x), "$")
    for name, r in results.items() if isinstance(results, dict) else ():
        where = f"$.results[{name}]"
        if not isinstance(r, dict):
            c.errs.append(f"{where}: expected an object")
            continue
        c.need(r, "median_ns", lambda x: _num(x) and x > 0, where)
        c.need(r, "spread", lambda x: _num(x) and x >= 0, where)
        c.need(r, "unstable", lambda x: isinstance(x, bool), where)
        c.need(r, "samples_ns", _positive_list, where)


def problems(doc: object) -> list[str]:
    """Returns every schema violation in doc (empty list = valid)."""
    if not isinstance(doc, dict):
        return ["document is not an object"]
    version = doc.get("schema_version")
    if version == 1:
        return _problems_v1(doc)
    if version != 2:
        return [f"$.schema_version: invalid value {version!r} (supported: {SUPPORTED_VERSIONS})"]
    c = _Checker()
    kind = c.need(doc, "kind", lambda x: x in KINDS, "$")
    if kind == "kernels":
        _kernels_problems(c, doc)
        return c.errs
    if kind == "extras":
        _extras_problems(c, doc)
    elif kind == "server":
        _server_problems(c, doc)
    elif kind == "startup":
        _startup_problems(c, doc)
    elif kind == "run":
        _run_problems(c, doc, "$", in_session=False)
    elif kind == "session":
        _session_problems(c, doc)
    return c.errs


def validate(doc: object) -> None:
    """Raises SchemaError listing every violation."""
    errs = problems(doc)
    if errs:
        raise SchemaError("; ".join(errs))
