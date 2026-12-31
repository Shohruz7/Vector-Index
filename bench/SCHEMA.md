# Results file schema (v1 and v2)

Every benchmark writes one JSON file to `bench/results/` with this shape. Producers:
- `build/release/vindex-bench` (C++): this index; brute force in M1, the HNSW sweep from M3
- `bench/run_hnswlib.py` (Python): the hnswlib baseline (FAISS joins in M3)

`bench/schema.py` validates it, and `bench/tests/test_schema.py` checks every committed results
file against it.

File name: `<name>-<YYYYMMDD>-<shortsha>.json`. Files are never overwritten: a second run on the
same day and commit gets `-r2`, `-r3`, and so on.

```jsonc
{
  "schema_version": 1,
  "name": "hnswlib-siftsmall",             // also the file-name prefix
  "library": {"name": "hnswlib", "version": "0.8.0"},
  "algorithm": "hnsw",                      // "bruteforce" | "hnsw"
  "dataset": {"name": "siftsmall", "n_base": 10000, "n_queries": 100, "dims": 128, "metric": "l2"},
  "env": {                                  // never invented: unknown values are "unknown"
    "git_commit": "…40 hex…", "git_dirty": false,   // dirty = tracked files modified
    "cpu_model": "Apple M5", "arch": "arm64", "os": "Darwin 25.6.0",
    "timestamp_utc": "2026-12-08T21:00:00Z",
    "…": "producer-specific extras: compiler + build_type (C++), python + package versions (Python)"
  },
  "config": {"k": 10, "threads": 1, "runs": 3, "warmup": 1, "…": "M, ef_construction, seed, …"},
  "build_seconds": 1.23,                    // null for brute force
  "points": [                               // one per search configuration (e.g. per ef_search)
    {
      "params": {"ef_search": 64},          // {} for brute force
      "recall_at_k": 0.987,                 // mean |top-k ∩ ground-truth top-k| / k
      "qps": {"median": 12345.6, "samples": [12001.2, 12345.6, 12400.1]},  // one per run
      "latency_us": {"p50": 75.1, "p99": 130.2, "n": 300, "pooled_over_runs": 3}  // or null
    }
  ]
}
```

Rules:
- QPS excludes dataset loading and index build. Single-threaded unless `config.threads` says so.
- `latency_us` is per query, pooled over all measured runs, nearest-rank percentiles. It's `null`
  for multi-threaded batch runs. On the Python side, per-query latency includes the Python call
  overhead of one `knn_query` call (a few µs), so compare it across libraries with care.
- Compare libraries **at equal recall**, never at equal `ef` (AGENTS.md).

## Schema v2 (M3)

v2 has two kinds of document. `schema.py` checks v1 and v2; every committed v1 file stays valid.

- **`"kind": "run"`:** one library at one build configuration (`M`, `ef_construction`) with its `ef_search` sweep. Producers (`vindex-bench --algorithm hnsw`, `run_hnswlib.py`, `run_faiss.py`) write these into the sweep's work directory (`bench/work/`, gitignored). Each point's `recall_at_k_tie_aware` is `null` here.
- **`"kind": "session"`:** what `bench/sweep.py` writes to `bench/results/`. It holds every run of one session, with `dataset` and `env` stated once and tie-aware recall filled in.

```jsonc
// kind "run" (fields a session's runs[] entries share, minus dataset and env)
{
  "schema_version": 2, "kind": "run",
  "name": "vindex-sift1m-M16-efc200",
  "library": {"name": "vindex", "version": "0.1.0",
              "build": null,                      // hnswlib: "shipped" | "portable"; else null
              "build_flags": "-O3 (Release)"},    // or null if unknown
  "algorithm": "hnsw",
  "distance_kernel": "scalar",                    // vindex: kernel chosen at run time; else null
  "variant": {"links": "flat", "visited": "generation", "prefetch": "all"},  // M4, vindex only; the default prefetch was "off" before M12b
  "dataset": {…as v1…}, "env": {…as v1…},          // run files only
  "config": {"k": 10, "threads": 1, "runs": 3, "warmup": 1,
             "min_sample_seconds": 1.0,           // each QPS sample repeats the queries until ≥ this
             "spread_threshold": 0.10, "max_reruns": 2,
             "M": 16, "ef_construction": 200, "seed": 100,
             "build_threads": 1},                 // M6, vindex only; absent = 1. > 1: not reproducible
  "build_seconds": 523.1,
  "build_stats": {"size": 1000000, "top_level": 4, "parent_fallbacks": 0,
                  "level_counts": […]},           // vindex only; null otherwise
  "links_bytes": 141000000,                       // M4: neighbour-list heap bytes; vindex only, else null
  "peak_rss_bytes": 905000000,                    // M4: peak resident memory of the producer process
  "points": [{
    "params": {"ef_search": 64},
    "recall_at_k": 0.987,                         // id-based (headline)
    "recall_at_k_tie_aware": 0.989,               // ann-benchmarks rule (ADR 0010); null in run files
    "unstable": false,                            // spread still > threshold after max_reruns
    "qps": {"median": 6012.3, "samples": [5998.1, 6012.3, 6040.0],   // final attempt
            "spread": 0.007,                      // (max - min) / median of samples
            "reruns": 0, "earlier_samples": []},  // one list per discarded attempt (kept, not used)
    "latency_us": {"p50": 160.2, "p99": 310.4, "n": 30000, "pooled_over_runs": 3},
    "search_stats": {                             // M4: mean per query, from an untimed pass
                                                  // (definitions below the example)
      "distance_computations": 1203.4,            // vindex: search_with_stats; FAISS: hnsw_stats.ndis
      "visited": 1180.2,                          // layer-0 nodes visited (null for FAISS)
      "hops": 95.1,                               // neighbour lists scanned
      "hops_per_layer": [91.0, 2.1, 1.0, 1.0]}    // vindex only
                                                  // search_stats is null for hnswlib (no counters)
  }]
}

// kind "session"
{
  "schema_version": 2, "kind": "session",
  "name": "sweep-sift1m-sift1m-full",
  "dataset": {…}, "env": {…},                    // git, CPU, OS, Python, packages
  "host": {
    "cloud": null,                                // or {"provider": "aws", "instance_type",
                                                  //     "region", "availability_zone", "ami_id"} (IMDSv2)
    "kernel": "6.8.0-1018-aws", "governor": "performance", "turbo": "on",
    "smt": "on", "power": "ac",                   // "unknown" when it can't be read
    "low_power_mode": false,                      // M4: macOS `pmset -g`; null on Linux / unreadable
    "pinning": "taskset:2 (sibling 6 idle)"       // or "none (macOS QoS user-interactive)"
  },
  "config": {"grid": "sift1m-full", "grid_sha256": "…", "grid_content": {…the grid file…}},
  "session": {
    "id": "…", "started_utc": "…", "finished_utc": "…", "complete": true,
    "resumes": ["2026-12-11T02:10:00Z"],          // each time the sweep was restarted
    "stages": {"verify_data_s": 1.2, "drift_start_s": 9.8, "units_s": 21000.0,
               "drift_end_s": 9.7, "merge_s": 30.1, "total_s": 21051.0},
    "drift": {"dataset": "siftsmall", "params": {"M": 16, "ef_construction": 200, "ef_search": 64},
              "threshold": 0.10,
              "start": {"vindex": 9100.0, "hnswlib-shipped": 5200.0, "faiss": 8700.0},
              "end":   {"vindex": 9050.0, "hnswlib-shipped": 5150.0, "faiss": 8600.0},
              "max_change": 0.011, "flagged": false}
  },
  "runs": [ {…a run, without schema_version, kind, dataset, env…} ]
}
```

v2 rules (in addition to the v1 rules above):
- **QPS sampling.** A point is rerun when `spread > spread_threshold`, at most `max_reruns` times. Earlier attempts are kept in `earlier_samples`; `median` and `spread` describe the final attempt. If it is still above the threshold, `unstable` is `true` and the point is kept.
- **Tie-aware recall** follows ann-benchmarks. A returned id counts when its distance to the query is at most the true k-th neighbour's distance + 1e-3. Distances are recomputed in float64 from the vectors (true Euclidean distance for `l2`, 1 − cos for `cosine`), never taken from a library.
- **Drift.** `max_change` is the largest `|end − start| / start` over libraries. `flagged` is true when it exceeds `threshold`; the file is still written.
- **Citability (ADR 0010).** A number is citable only from a session (or an `extras` file, under Amendment 5; it has no `complete` field) with `git_dirty: false`, `complete: true`, and `drift.flagged: false`. From M4, also no invocation with `low_power_mode: true`; sessions that predate the field (M3b) are reported as "Low Power Mode not recorded".
- **M4 fields** (`variant`, `links_bytes`, `peak_rss_bytes`, `search_stats`, `host.low_power_mode`, and `sweep_unit` on each session run) are optional, so older files stay valid; when present they are checked. `peak_rss_bytes` is `null` when it couldn't be read; `low_power_mode` is `null` on Linux, and `null` on macOS makes a session not citable.
- **int8 runs (M7).** `vindex-bench --quant int8` sweeps the f32 index, calls `quantize()`, then sweeps every `ef` again per `--rerank-k` on the same graph. Only then does a run have `config.quant` and `config.rerank_k`, `quantize_seconds`, `memory`, and, on int8 points, `params.quant`, `params.rerank_k` and `search_stats.rerank_distances`; `-int8` is added to its name. `memory` holds three samples (`f32`, `int8` after `quantize()`, `int8_after_search`), each with the index's `f32_heap_bytes`, `f32_file_bytes`, `code_bytes`, `link_bytes` and the process's current `resident_bytes`, `anonymous_bytes`, `file_backed_bytes`, `footprint_bytes` (`null` if unreadable; the footprint is macOS `phys_footprint`, the better measure of what was freed there, and `null` on Linux; Linux does not count a tmpfs file as file-backed). The search list is `max(ef, k, rerank_k)`, so equal `ef` is not a fair comparison: compare QPS at equal recall. The page cache is warm (the file was just written).
- **`search_stats` definitions.** `distance_computations`: every distance computed for the query, i.e. the entry point, each neighbour scanned in the greedy descent of the upper layers, and each newly visited layer-0 node. `visited`: layer-0 nodes newly marked visited (including the entry point). `hops`: one per neighbour-list scan, i.e. each greedy sweep on an upper layer (including the final one that finds nothing closer) and each candidate expanded on layer 0. FAISS 1.16.1's `hnsw_stats` (`ndis`, `nhops`) use the same rules except that `ndis` does not count the entry-point distance, so vindex's count is FAISS's definition + 1 per query.
- **Kernel micro-benchmarks (M5).** `bench/kernels.py` writes `"kind": "kernels"`: `env`, `host`, `distance_kernel` (the one dispatch chose), `config`, and `results`, which maps `<function>/<kernel>/<dims>` to `median_ns`, `spread`, `unstable` (spread above 10%) and every `samples_ns`. `dispatched` in place of a kernel means the public function. Not citable when unstable, on battery, or in Low Power Mode.
- **int8 and build scaling (M12b).** `bench/extras.py` writes `"kind": "extras"`: `name`, `env`, `host` and `drift` (as in a session, but `drift` is at the top level) and `runs`, a list of complete `"kind": "run"` documents: one int8 run, then builds with 2, 4, 8 and 1 threads (`config.build_threads`). Every run has the file's commit and dirty flag, and its tie-aware recall filled in. There is one build per thread count, so build scaling is indicative.
- **Saved indexes (M8).** `vindex-bench --save-index DIR` adds `saved` to a run: `seconds` and `file_bytes` for `f32` and, with `--quant int8`, `int8`. `--open-index FILE` opens a file instead of building, so `build_seconds` and `config.build_threads` are `null`, and adds `open`: `mode` (`load` or `mmap`), `file_bytes`, `seconds` to open, `first_result_seconds` counted from the start of the open, `first_queries` (`n`, `ef_search`, `rerank_k`, and the `seconds` that the first `n` queries took one by one), `memory` after those queries, and `pages` for the open and for the queries: `major_faults` and `blocks_read` from getrusage. They tell a cold start from a warm one. Reading a mapped file shows up as major faults only when its pages weren't in memory.
- **Start-up files (M8).** `bench/startup.py` writes `"kind": "startup"`: `name`, `env`, `host`, `build` (the run that built and saved the index) and `runs`, one `--open-index` run per sample, each in its own process, with `open.cache` (`cold`: after `purge`; `warm`: the file was read just before). Not citable: a Mac measurement without a drift check.
- **The HTTP server (M11b).** `bench/server.py` writes `"kind": "server"`: `name`, `env`, `host`, `drift` (top level) and `dataset`, then:
  - `writes`: per durability, group wait and points per request, `points_per_second` into a new, small collection, request latency and `requests_per_sync`. `load`: the whole dataset, durable. Unlike `writes`, it includes a full snapshot every `snapshot_points` points.
  - `searches`: per number of clients, `ef` and `searches_at_once` (`VINDEX_SEARCHES`; the default is one per core), the recall of the ids that came back over HTTP, `qps`, latency, and `index_us_mean`, the time in the index without HTTP and JSON (from `/metrics`).
  - `ceiling`: requests per second of the same clients on `GET /health`. A search rate near it shows the limit of HTTP, not of the index. `client_cpu` near 1 means that the clients were the limit.
  - `recovery`: seconds from the start of the process, after `kill -9`, to the first answer, with `wal_points` points in the log. The page cache is warm.
  - Clients and server share the machine: no network is included. Never compare these with the library's QPS as if they were the same measurement.
- **Ablation sessions.** With more than one vindex variant, `sweep.py` runs the default again after the variants of each build (unit `vindex[default-end]-…`, recorded in `sweep_unit`); `analyze.py --ablation` uses its change from the first default run as part of the noise floor. With `rounds` > 1 there is no closing run: each variant runs once per round (order reversed on alternate rounds), each run records `sweep_round` (1-based), and the report pairs every variant with the same round's default.
