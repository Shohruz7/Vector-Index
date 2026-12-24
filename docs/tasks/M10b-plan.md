# M10b: implementation plan

Status: accepted 2026-12-23 (self-approved under the human's standing approval, see [decisions](../progress/M10-python-bindings/decisions.md)).

Task: [M10.md](M10.md), M10b part. Decisions: [ADR 0013](../adr/0013-python-bindings.md). Builds on M10a.

## Files

| File | Role |
|---|---|
| `LICENSE`, `python/pyproject.toml` | MIT, and the licence and `[tool.cibuildwheel]` settings in the package |
| `.github/workflows/release.yml` | Builds, tests and publishes the wheels |
| `bench/run_vindex_py.py`, `bench/tests/test_run_vindex_py.py` | Harness adapter and its test |
| `.github/workflows/ci.yml` | Runs the adapter test in `bench-harness` |
| `examples/rag_demo.py`, `examples/rag_questions.json` | Demo and its fixed question set |
| `python/tests/test_rag_demo.py` | Splitting and retrieval with a fake embedder |
| `README.md` | Install, example, demo; the compiler requirement becomes GCC 13+, since `std::format` needs it |

## Steps
Each ends with its checks passing and a commit.

1. **Licence and wheel settings.** The licence file must end up inside the wheel, although it sits above `python/`.
   - `[tool.cibuildwheel]`: `build = "cp312-*"`, `skip = "*musllinux*"`, `manylinux_2_28` (GCC 14) on both Linux architectures, `MACOSX_DEPLOYMENT_TARGET = "14.0"`.
   - The test command runs the pytest suite, then again with `VINDEX_FORCE_SCALAR=1`.
   - Check locally: build the macOS wheel, install it in an empty environment outside the repo, run the suite there.
2. **`release.yml`.** Matrix: `ubuntu-latest`, `ubuntu-24.04-arm`, `macos-15`.
   - cibuildwheel 4.4.0 runs from the repo root on `./python`, so that `../src` is inside the project it copies.
   - Each job also installs its wheel on Python 3.14 and runs the suite, to prove the stable ABI works.
   - Triggers: tags `v*`, manual, and pull requests that touch the packaging files. The last one is needed because GitHub offers manual runs only once the workflow is on `main`.
   - Publishing is a separate job, on tags only, and the only one with write permission. It fails if the tag doesn't match the package version, then creates the release with the wheels and `SHA256SUMS`.
3. **Harness adapter.** Same shape as `run_hnswlib.py`, one thread, library name `vindex-py` so its files can't be mistaken for `vindex-bench` results. Not added to `sweep.py` or to `bench/`'s dependencies; run it with `uv run --with ../python`.
   - The test runs it and `vindex-bench` on siftsmall and compares recall at every `ef`. It skips if `vindex` isn't installed; CI installs it and sets a variable that turns the skip into a failure.
4. **Demo.** `rag_demo.py "question"` prints the best passages with file and heading. Dependencies are declared inside the script (fastembed, NumPy).
   - Corpus: `SPEC.md`, `docs/adr/`, `docs/progress/`. Split at headings, then at paragraphs, to about 200 words.
   - Embeddings: fastembed with `BAAI/bge-small-en-v1.5` (Apache-2.0 library, MIT model, 384 dimensions, no PyTorch). Cosine metric. The model is cached in `.cache/`, which is gitignored.
   - `--check` runs the question set and exits 1 if an expected file is missing from the top 5.
   - **Write the questions before the first run.** If one fails, fix the splitting or retrieval, or report the failure. Don't swap the question.
5. **README.** Run every command as written.
6. **Verify and wrap** as in M10a.

## Risks

| Risk | Checked in |
|---|---|
| The Linux build container can't see `../src` | Step 2, in CI, or locally if Docker is running |
| The library doesn't build with the manylinux toolchain | Same |
| Retrieval misses a question | Step 4; reported as it is |
| The first demo run needs a model download | Documented in the README |
