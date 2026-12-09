# Results file schema (v1)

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
