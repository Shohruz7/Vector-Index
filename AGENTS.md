# AGENTS.md: Vector-Index

You are working on **Vector-Index**: HNSW vector search built from scratch in Rust, with SIMD distance kernels, int8 quantization, mmap persistence, concurrent and filtered search and Python bindings, benchmarked against hnswlib and FAISS.

This file is the single source of truth for any coding agent (Claude Code, Codex, Gemini, DeepSeek, Cursor). Tool-specific files only point here.

## Read first, every session

1. `docs/PROGRESS.md`: current task, what's done, what's next, open questions.
2. The active task file in `docs/tasks/` (named at the top of PROGRESS.md).
3. The `SPEC.md` sections that task references, plus any ADRs in `docs/adr/` it lists.

Do not write code until you have read these three.

## Commands

| Task | Command |
|---|---|
| Install | `make setup` (rust components; uv sync in `bench/`) |
| Build | `make build` |
| Download datasets | `make data` (SIFT1M, siftsmall, GloVe-100 into `data/`, gitignored) |
| Format | `make fmt` |
| Lint | `make lint` (rustfmt check + clippy `-D warnings`) |
| All tests | `make test` (includes recall regression on the 10K subset) |
| Fast tests | `make test-fast` |
| Python bindings | `make py` (maturin develop in `python/`) |
| Benchmark (local) | `make bench DATASET=sift1m` (**ask first; long-running**) |
| Benchmark (cloud, c7i + c7g) | `uv run python bench/cloud.py` → creates, runs, collects, destroys (**always ask; costs money**) |
| Perf gate | `cargo bench --bench iai` (instruction counts; used in CI) |
| Sweep one config | `cargo run --release --bin vindex-bench -- --dataset siftsmall --m 16 --ef-construction 200` |

Infrastructure standards (OIDC, no NAT, SSM-only access, budgets, tagging) are in `docs/CONVENTIONS.md` → Infrastructure baseline. Follow them for anything under `infra/`.

## Repo map

```
src/
  graph/      layers, neighbour lists, insert, search, selection heuristic
  storage/    contiguous aligned vector storage (f32, int8)
  distance/   scalar, AVX2, AVX-512, NEON kernels + runtime dispatch (unsafe allowed here)
  quant/      int8 scalar quantizer, re-rank
  persist/    save/load, mmap (unsafe allowed here)
  filter/     pre-filter and post-filter strategies
  data/       fvecs/ivecs/HDF5 loaders, ground truth, recall@k
  bin/vindex-bench.rs   CLI: load dataset, build, sweep ef, write JSON (used by bench/)
  lib.rs      public Index API
benches/      criterion micro-benchmarks
python/       PyO3 crate (maturin), workspace member
server/       HTTP server: collections, WAL, snapshots (local + S3), recovery; workspace member
scripts/      fetch_data.sh and helpers
infra/        AWS CDK (TypeScript): BenchStack (c7i + c7g), optional ServerStack
bench/        Python harness: hnswlib + FAISS comparison, sweeps, plots; bench/results/ written by scripts only
data/         datasets (gitignored, created by `make data`)
docs/         SPEC, ADRs, tasks, progress, prompts
```

## How we work

- **One task at a time.** Work only on the task named in PROGRESS.md. Don't build ahead; put ideas under "Later" in PROGRESS.md.
- **Plan before code.** Propose a plan (files to touch, approach, tests, risks) and wait for approval, unless the human says "go".
- **Accepted ADRs are binding.** If the code seems to need a different decision, stop and say so. Never silently diverge.
- **Small commits** with clear messages, e.g. `feat(graph): flat layer-0 neighbour blocks`. Work on a branch `task/<id>-<slug>`. **Never push**; the human pushes.
- **Tests ship with the code.** A bug fix starts with a failing test.
- **Dependencies:** no new dependency without one line saying why and what the alternative was.
- **No paid API calls in tests.** Use mocks or recorded fixtures. Real calls only through `make eval` / `make bench`, and only with explicit human approval.
- **Numbers are sacred.** Never edit files in `bench/results/`. Never invent, round up or "estimate" a number in README or docs; copy it from a results file and cite the file.
- **Secrets:** never read, print or commit `.env` or keys.
- **When blocked or unsure:** stop and ask, offering 2-3 concrete options. Don't guess.

## Definition of done (every task)

- [ ] Every acceptance criterion in the task file is met
- [ ] `make lint` and `make test` pass
- [ ] New or changed behaviour has tests, including failure paths
- [ ] `docs/PROGRESS.md` updated: done, next, decisions, open questions
- [ ] A short summary for the human: what changed, why, and what to review closely

## Project-specific rules

- **Correctness before speed.** Every optimisation shows recall unchanged on the 10K test subset and includes a criterion or harness before/after.
- **`unsafe` only in `distance/` and `persist/`**, every block with a `// SAFETY:` comment (clippy `undocumented_unsafe_blocks` enforces this). Every SIMD kernel has a property test against the scalar version.
- **Recall is never reported without ground truth.** Brute-force search is the oracle in tests.
- **Benchmarks are single-threaded unless stated**, and always record the CPU model.
- **Datasets are never committed.** `make data` fetches them.
- **QPS comparisons are made at equal recall**, never at equal `ef`.
- **Server durability:** never acknowledge a write in `durable` mode before its WAL record is fsynced; any change to `server/wal*` needs the crash-recovery harness to pass.

## Reusable workflows

Step-by-step prompts live in `docs/prompts/`:

| Workflow | File | Use it to |
|---|---|---|
| task | `docs/prompts/task.md` | Turn a SPEC milestone into a task file (no code) |
| milestone | `docs/prompts/milestone.md` | Plan and implement a task |
| review | `docs/prompts/review.md` | Review the current branch's diff |
| adr | `docs/prompts/adr.md` | Draft an architecture decision record |
| explain | `docs/prompts/explain.md` | Teach the human a module + quiz them |
| bench | `docs/prompts/bench.md` | Run a benchmark and record results honestly |
| wrap | `docs/prompts/wrap.md` | Close out a task |

In Claude Code these are slash commands (`/task M2`). In other tools: "Follow `docs/prompts/<name>.md` with argument X."
