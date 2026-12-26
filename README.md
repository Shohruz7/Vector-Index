# Vector-Index

> HNSW vector search built from scratch in C++20, with SIMD distance kernels, int8 quantization, mmap persistence, concurrent and filtered search and Python bindings, benchmarked against hnswlib and FAISS.

**Status:** in development. See `docs/PROGRESS.md`.

## Why this is hard
_(3 lines. Fill in once the core is built.)_

## Architecture
_(diagram goes here; see SPEC.md §4 for the draft)_

## Results
_(table of headline numbers, each linked to `docs/benchmarks.md`; filled only from `bench/results/`)_

## Setup
Requires a C++20 compiler (Xcode command line tools on macOS, or GCC 13+ / Clang 16+ on Linux, for `std::format`), CMake 3.25+, Ninja and uv. clang-format and clang-tidy are fetched automatically, pinned, through uv.

macOS:
```
xcode-select --install
brew install cmake ninja uv
```

## Quickstart
```
make setup      # configures the dev (ASan/UBSan) and release builds, installs the bench env
make test       # sanitizer build + release build
make dev        # release build + sweep on siftsmall (after M2)
```

## Python
Needs Python 3.12 or later. From a checkout, with the tools from [Setup](#setup):
```
uv venv --python 3.12
uv pip install ./python
uv run --no-project python your_script.py
```
Tagged releases attach wheels for Linux (x86_64, aarch64) and macOS (Apple silicon, 14 or later); give `uv pip install` the file instead of `./python`. The package is called `vindex-hnsw` and imported as `vindex`. **Don't `pip install vindex`:** on PyPI that is an unrelated project.

```python
import numpy as np
import vindex

vectors = np.random.default_rng(0).random((10_000, 128), dtype=np.float32)
index = vindex.Index(128, "cosine", capacity=10_000)
index.add(vectors, threads=4)
ids, distances = index.search(vectors[:5], k=10, ef=64)

index.save("docs.vidx")                            # one file, replaced all at once
index = vindex.Index.load("docs.vidx")             # reads and checks everything
index = vindex.Index.load("docs.vidx", mmap=True)  # leaves the vectors on disk; read-only
```
Vectors can have tags, and a search can ask for them. A list means any of its values; all keys must match:
```python
index = vindex.Index(128, capacity=10_000)
index.add(vectors, tags=[{"lang": "en", "year": 2020 + i % 7} for i in range(len(vectors))])
ids, distances = index.search(vectors[:5], k=10, ef=64, filter={"lang": "en", "year": [2025, 2026]})
```
Arrays must be C-contiguous `float32`; nothing is converted or copied behind your back. `help(vindex.Index.add)` explains ids and what happens when a row is rejected.

### Demo: ask this repo questions
Finds the passages in `SPEC.md`, `docs/adr/` and `docs/progress/` that best answer a question, with a small embedding model that runs locally. It quotes; it doesn't generate text. No API key; the first run downloads the model.
```
uv run --with ./python examples/rag_demo.py "How do searches avoid locks?"
uv run --with ./python examples/rag_demo.py --check    # 8 fixed questions: is the expected file in the top 5?
```

## Design decisions
See `docs/adr/`.

## Limitations and next steps
_(be honest; this section signals judgment)_

## License
MIT, see [LICENSE](LICENSE).

## Working on this repo with coding agents
See `AGENTS.md` and `docs/AGENT_SETUP.md`.
