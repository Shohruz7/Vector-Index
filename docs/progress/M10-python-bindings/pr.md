# M10: Python bindings, wheels and a RAG demo

## Summary
`import vindex` builds and searches an index from NumPy arrays, without copying them and without holding the GIL. One wheel per platform covers Python 3.12 and later. A small demo answers questions about this repo's own docs by quoting them.

## Changes
- `python/`: nanobind bindings, tests and wheel settings. The distribution is called `vindex-hnsw`, because `vindex` on PyPI is an unrelated project.
- `release.yml`: builds and tests wheels for Linux x86_64, Linux aarch64 and macOS arm64. A `v*` tag publishes them. Pull requests that change what goes into them only build and test.
- `ci.yml`: job `python` (x86_64, aarch64, and x86_64 under ASan + UBSan) and the harness adapter in `bench-harness`.
- `bench/run_vindex_py.py`: runs the bindings through the harness as `vindex-py`. `sweep.py` doesn't use it.
- `examples/rag_demo.py` with 8 fixed questions.
- `make test-py`; `make test`, `make lint` and `make fmt` now cover `python/`.
- MIT licence. README: Python section, and GCC 13+ instead of 12+ (`std::format` needs it).
- ADR 0013 (new), ADR 0011 (corrected), and one exception to the raw-pointer rule in `AGENTS.md`.
- New dependencies: nanobind, scikit-build-core and cibuildwheel (named in the SPEC), and fastembed (demo only; the alternative, sentence-transformers, pulls in PyTorch).

Nothing in `src/` or `include/` changed.

## How it was tested
See `results.md` in this folder. `make lint`, `make test` and `make test-tsan` pass on the Mac with `origin/main` merged. In Docker: pytest under ASan + UBSan on aarch64, and both Linux wheels (x86_64 under emulation).

**Not tested yet, only GitHub can show it:** `release.yml` and the new CI steps have never run there. That includes the sanitizer job on x86, and `make lint` on Ubuntu with the bindings.

## Acceptance criteria
`docs/tasks/M10.md`: four are open, all waiting for GitHub:
- the `python` job on x86_64, on aarch64 and under the sanitizers;
- `make lint` and `make test` in CI;
- the three wheels built by `release.yml`;
- the harness adapter in CI.

## Review closely
1. `view`, `as_array` and `to_numpy` in `python/src/bindings.cpp`: memory coming in and going out.
2. `for_each_row` in the same file: the only place the GIL is released.
3. `LICENSE` and the name `vindex-hnsw`: chosen by the agent. Confirm them before pushing.

## After merging
- Update `docs/PROGRESS.md` (not edited here because other tasks are active): M10 done, `quant` in Python follows M7, ADR 0013 in the decision log.
- Before the first `v*` tag, start `release.yml` by hand once and check all three wheels.
