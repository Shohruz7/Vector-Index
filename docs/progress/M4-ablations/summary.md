# M4: what was built (ablation code, counters, harness; SIFT1M indicative)

Branch `task/M4-ablations` · task file `docs/tasks/M4.md` · ADRs 0001, 0010 (Amendment 3 added), 0011, 0012 · status: **done** (PRs #7, #8; 2026-12-12). M4b's SIFT1M sessions are indicative only, see [results](results.md); the citable run is in M12

## The pieces
| Piece | Where | What it does |
|---|---|---|
| Prefetch policy | `src/graph/policies.hpp` | `NoPrefetch` (default), `NextNeighborPrefetch` (SPEC §6.1), `AllNeighborsPrefetch` (every neighbour's vector before any distance); third template parameter of `HnswGraph` |
| Per-call counters | `src/graph/policies.hpp`, `hnsw.hpp` | `NoStats` / `SearchCounters` as a compile-time parameter of `search`, `search_layer`, `greedy`. Counts distances, layer-0 visited nodes, hops per layer. Plain `search()` and `insert()` use `NoStats`: no counting code |
| Link memory | `src/graph/link_store.hpp` | `memory_bytes()` on both stores (allocated capacity); graph exposes `links_bytes()` |
| One index code path | `src/index_core.hpp/.cpp` | `IndexCore<Graph>`: validation, labels, cosine scratch, two-phase insert. `Index` wraps `IndexCore<DefaultGraph>`; 6 cores instantiated for the bench |
| Public API | `include/vindex/index.hpp` | `Index::search_with_stats(query, k, ef)` → results + that search's counters; same errors as `search` |
| Bench variants | `tools/bench_variant.*`, `tools/bench_run.cpp` | `vindex-bench --variant links=…,visited=…,prefetch=…`; 6 supported variants, others rejected before loading data; untimed counting pass per `ef`; `variant`, `links_bytes`, `peak_rss_bytes` in the run file |
| Python capture | `bench/envinfo.py`, `producer.py`, `run_faiss.py`, `schema.py` | Low Power Mode from `pmset -g`; peak RSS; FAISS `hnsw_stats` (distances, hops); optional schema v2 fields |
| Sweep variants | `bench/sweep.py`, `bench/grids/*ablation*.json` | each variant is a unit (`vindex[nested]-M16-efc200`); merge fails (exit 4) unless every variant returned the default's ids at every `ef` |
| Analysis | `bench/analyze.py` | `--ablation` report; Low Power Mode on → not citable; variant labels in the normal report |
| CI | `.github/workflows/ci.yml` | siftsmall ablation smoke sweep + `analyze.py --ablation` on every PR |

## Variants (each changes one thing from the default)
| Name | Links | Visited | Prefetch |
|---|---|---|---|
| default | flat | generation | off |
| nested | nested | generation | off |
| unordered | flat | `unordered_set` | off |
| bitset | flat | bitset | off |
| prefetch-next | flat | generation | next neighbour |
| prefetch-all | flat | generation | all neighbours |

## Acceptance criteria (M4a)
- [x] Variant equivalence property covers both prefetch policies: all 8 graph instantiations return identical results (`tests/hnsw_variants_test.cpp`).
- [x] `search_with_stats` equals `search` (RapidCheck property); counters exact on a hand-built 6-node graph (6 distances, 4 visited, hops {3, 2}) for all three prefetch policies (`tests/hnsw_stats_test.cpp`).
- [x] Plain `search()` uses `NoStats` (empty, `static_assert`ed); graph size unchanged by the prefetch parameter (`static_assert`).
- [x] `links_bytes` matches hand-computed values for both stores.
- [x] `--variant` rejects malformed, unknown, repeated and unsupported variants before loading data; the default still gives recall 0.969 on siftsmall (release test).
- [x] The merge fails when one variant's ids differ (fake producer, `test_variant_with_different_ids_fails_the_merge`).
- [x] `analyze.py --ablation` reports known ratios and verdicts on a hand-made session, including "no measurable difference" inside the spread and at it.
- [x] `run_faiss.py` records `hnsw_stats` per point (tiny fixture).
- [x] Low Power Mode recorded (on, off, missing line, no `pmset`); on → not citable; missing → a note. M3b write-ups carry the note.
- [x] CI runs the ablation smoke sweep and report (added; first CI run on the PR).
- [x] `make lint`, `make test`, `make test-tsan`, ruff and pytest pass locally (CI: on the PR).

M4b criteria (SIFT1M run, write-up, ADR 0001 amendment) are open; see `docs/tasks/M4.md`.
