# M10: what was built (Python bindings, wheels, RAG demo)

Branch `task/M10-python-bindings` · task file `docs/tasks/M10.md`, plans `M10a-plan.md` and `M10b-plan.md` · ADR 0013 (new), 0011 (corrected) · status: **done** (PR #17 merged 2026-12-24)

## The pieces
| Piece | Where | What it does |
|---|---|---|
| Bindings | `python/src/bindings.cpp` | Checks arrays, releases the GIL, returns NumPy arrays |
| Worker loop | `python/src/parallel_for.hpp` | Splits rows over threads. No Python in it, so the C++ tests run it under TSan |
| Package | `python/pyproject.toml`, `python/CMakeLists.txt` | Distribution `vindex-hnsw`, imported as `vindex`; builds the library from the repo root |
| Tests | `python/tests/`, `tests/parallel_for_test.cpp` | API, errors, threads, GIL, no-copy, same ids as `vindex-bench` |
| Wheels | `.github/workflows/release.yml` | Linux x86_64 and aarch64, macOS arm64; a `v*` tag publishes them |
| Harness adapter | `bench/run_vindex_py.py` | Runs the bindings through the harness as `vindex-py`; not used for claims |
| Demo | `examples/rag_demo.py` | Finds passages in this repo's docs that answer a question |

Nothing in `src/` or `include/` changed.

## Not in M10
`quant` (after M7), `save` and `load` (M8), deletes and filters (M9), PyPI.
