# M3: what was built (M3a harness + M3b SIFT1M run)

Branch `task/M3-comparison-harness` · task file `docs/tasks/M3.md` · ADR 0010 (accepted, two amendments) · status: **M3 done**. M3a merged (PR #5); M3b on `task/M3b-sift1m-run`

## The harness
| Piece | Where | What it does |
|---|---|---|
| Build counters | `include/vindex/index.hpp` `Index::stats()` | size, top level, parent fallbacks, level histogram; computed on demand |
| C++ producer | `tools/`, `vindex-bench --algorithm hnsw` | build, ef sweep, QPS samples with spread/rerun rule, per-query latency, ids as `.npy`, `build_stats` |
| Results schema v2 | `bench/schema.py`, `bench/SCHEMA.md` | `run` (one library build) and `session` (merged) documents; v1 files still valid |
| Shared Python | `bench/timing.py`, `recall.py`, `qos.py`, `envinfo.py` | same sampling rules as C++; tie-aware recall (float64); macOS QoS; host block incl. IMDSv2 on EC2 |
| Python producers | `bench/producer.py`, `run_hnswlib.py`, `run_faiss.py` | one runner, two adapters, both single-threaded |
| hnswlib builds | `bench/hnswlib_envs.py` | builds `shipped` and `portable` environments itself, so the labels are true |
| Session runner | `bench/sweep.py`, `bench/grids/*.json` | builds what it measures, drift → units → drift → merge; resumable; exit 0/1/2/3/4; the command M12 runs on AWS |
| Analysis | `bench/analyze.py` | frontier, QPS at 0.95, ratios, citability, markdown table, two plots |
| CI | `.github/workflows/ci.yml` `bench-harness` | smoke sweep of all four libraries on siftsmall + analysis, every PR |

## How a comparison runs
1. `sweep.py` checks both datasets load, builds `vindex-bench` (release) and both hnswlib environments, then times each library at the reference point on siftsmall (drift start).
2. One subprocess per (library, M, efC) in the grid, pinned with `taskset` on Linux. Each writes a v2 run file and the ids it returned.
3. Drift end, then the merge: recall recomputed from the ids and checked against each producer's, tie-aware recall added, one session file written to `bench/results/` (never overwriting).
4. `analyze.py` reads that file and decides whether it is citable, checking every run's own provenance. Nothing is measured there.

## Acceptance criteria (M3a)
- [x] `vindex-bench --algorithm hnsw` writes a valid v2 file; recall 0.969 at ef 16 (M 16, efC 200, seed 100), matching M2.
- [x] `Index::stats()`: 0 parent fallbacks on siftsmall, histogram sums to size (10,000).
- [x] Tie-aware recall matches hand-computed fixtures; ≥ id recall on every point of a real run (now enforced by the merge).
- [x] Smoke sweep runs all four libraries headless and writes one merged file with env, host, pinning, drift and stage times.
- [x] Every committed v1 results file still validates.
- [x] Interpolation fixture returns the known value; above and below the frontier both refuse to interpolate; dominated points dropped.
- [x] Drift: 9% passes, 11% is flagged.
- [x] CI `bench-harness` runs the smoke sweep (green on PR #5).
- [x] `make lint` and `make test` pass in CI (all 7 checks green on PR #5).

## M3b: the SIFT1M run
- [x] Full grid, one session, clean tree, drift passed (0.043): `bench/results/sweep-sift1m-sift1m-full-20261210-bb0dddc.json`.
- [x] `analyze.py`: QPS at 0.95 for every library, brackets, conservative value, the shipped ratio (**1.77×**), plots in `docs/img/`.
- [x] `docs/benchmarks.md` and `results.md` updated, every number cited, labelled macOS / Apple M5 / scalar.
- [x] M2's open questions answered: 0 parent fallbacks in all 9 builds; recall within 0.0007 of hnswlib at M16 efC200 at every ef.

Headline (Mac, scalar, not a resume claim): vindex 6,191 QPS, hnswlib shipped 3,493, FAISS 7,210 at recall 0.95. Details: [`results.md`](results.md).
