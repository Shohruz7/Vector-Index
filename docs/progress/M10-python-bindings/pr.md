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
See `results.md` in this folder. `make lint`, `make test` and `make test-tsan` pass on the Mac with `origin/main` (M7 and M12b included) merged. In Docker: pytest under ASan + UBSan on aarch64, and both Linux wheels (x86_64 under emulation).

On GitHub: all three wheels, the Python tests on x86_64 and aarch64, the sanitizer job and the harness adapter pass. The macOS wheel is built on `macos-26`, because AppleClang 17 on `macos-15` hides `std::jthread`.

**Not tested:** publishing. It runs only on a `v*` tag.

## Acceptance criteria
`docs/tasks/M10.md`: all ticked.

## Review closely
1. `view`, `as_array` and `to_numpy` in `python/src/bindings.cpp`: memory coming in and going out.
2. `for_each_row` in the same file: the only place the GIL is released.
3. `LICENSE` and the name `vindex-hnsw`: chosen by the agent. Confirm them before the first release.

## After merging
- Update `docs/PROGRESS.md` (not edited here because other tasks are active): M10 done, `quant` in Python follows M7, ADR 0013 in the decision log.
- After the first `v*` tag, check the release page: publishing has never run.
