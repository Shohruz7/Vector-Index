# Vector-Index

> HNSW vector search built from scratch in C++20, with SIMD distance kernels, int8 quantization, mmap persistence, concurrent and filtered search and Python bindings, benchmarked against hnswlib and FAISS.

**Status:** the core, server and AWS benchmarks are done. See `docs/PROGRESS.md`.

## Why this is hard
A graph index is mostly random memory reads, so layout, visited-node tracking and prefetching decide its speed.
Searches run without locks while other threads insert, and every layer-0 node must stay reachable.
A server on top must never acknowledge a write that a crash could lose.

## Architecture
```
server/      HTTP API · write-ahead log · snapshots (disk, S3) · recovery
python/      nanobind bindings
src/graph/   HNSW layers, neighbour lists, search, insert
src/storage/ aligned f32 and int8 vectors      src/persist/  save, load, mmap
src/distance/ scalar · AVX2 · AVX-512 · NEON, chosen at run time
```

## Results
SIFT1M, recall@10 = 0.95, single thread. Method, tables and files: [`docs/benchmarks.md`](docs/benchmarks.md).

| | c7i (x86) | c7g (ARM) |
|---|---|---|
| vindex QPS † | 7,178 | 5,669 |
| hnswlib (shipped) QPS † | 6,909 | 2,950 |
| FAISS QPS † | 7,386 | 8,149 |
| int8 QPS at equal recall, against f32 | 1.50× | 2.02× |

† The drift check (10% limit) flagged both sessions; see [the details](docs/benchmarks.md#aws-sift1m-comparison-m12b). FAISS is faster than vindex on both; hnswlib has no ARM SIMD. Compare within a column, not across machines. The int8 ratios come from a separate session with its own f32 speeds (7,772 and 6,001 QPS), so do not multiply them into the row above.

![Recall against queries per second on c7i, SIFT1M](docs/img/sweep-sift1m-sift1m-full-c7i.2xlarge-20261231-2dd1e65-frontier.png)

*c7i, each library's best builds; flagged by the drift check, see † above.*

int8 cuts vector storage 4× (vectors and graph links together: 2.40×). The HTTP server on c7i answered 15,276 searches/s at 5.56 ms p99 (64 clients, recall 0.963) and, measured separately, 4,978 durable single writes/s; it was measured before prefetching became the default ([details](docs/progress/M11-server/results.md)).

**Crash safety:** no acknowledged write was lost in 200 random `SIGKILL`s of the server (on a Mac), or in 5 more on the AWS deployment.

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
make data       # downloads siftsmall, SIFT1M and GloVe-100 into data/
make dev        # release build + sweep on siftsmall (needs make data)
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

## Server
An HTTP server with named collections, a write-ahead log and snapshots. With Docker:
```
docker build -t vindex-server .
export VINDEX_READ_TOKEN=$(openssl rand -hex 32) VINDEX_WRITE_TOKEN=$(openssl rand -hex 32)
docker run -d --name vindex -p 127.0.0.1:8080:8080 -v vindex:/data \
  -e VINDEX_READ_TOKEN -e VINDEX_WRITE_TOKEN vindex-server

curl -X PUT localhost:8080/collections/demo -H "Authorization: Bearer $VINDEX_WRITE_TOKEN" \
  -d '{"dims": 3, "capacity": 1000, "metric": "cosine"}'
curl -X POST localhost:8080/collections/demo/points -H "Authorization: Bearer $VINDEX_WRITE_TOKEN" \
  -d '{"points": [{"id": 1, "vector": [1, 0, 0]}, {"id": 2, "vector": [0, 1, 0]}]}'
curl -X POST localhost:8080/collections/demo/search -H "Authorization: Bearer $VINDEX_READ_TOKEN" \
  -d '{"vector": [0.9, 0.1, 0], "k": 1}'
```
There is no TLS, so keep the port on localhost. S3 copies, restore and the AWS deployment are in the [runbook](docs/runbooks/server.md).

## Design decisions
See `docs/adr/`.

## Limitations and next steps
- FAISS is faster than vindex in both AWS comparisons, most clearly on ARM.
- The full comparisons were flagged by the drift check and were not rerun.
- A quantized index is read-only, and int8 is not in the Python bindings.
- The server is one process: no replication, no TLS; the 200-kill crash test covers a killed process, not a power cut.
- Filtered search has no SIFT1M benchmark; nothing was measured on GloVe.

## License
MIT, see [LICENSE](LICENSE).

## Working on this repo with coding agents
See `AGENTS.md` and `docs/AGENT_SETUP.md`.
