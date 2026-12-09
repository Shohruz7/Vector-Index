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
Requires a C++20 compiler (Xcode command line tools on macOS, or GCC 12+ / Clang 16+ on Linux), CMake 3.25+, Ninja and uv. clang-format and clang-tidy are fetched automatically, pinned, through uv.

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

## Design decisions
See `docs/adr/`.

## Limitations and next steps
_(be honest; this section signals judgment)_

## Working on this repo with coding agents
See `AGENTS.md` and `docs/AGENT_SETUP.md`.
