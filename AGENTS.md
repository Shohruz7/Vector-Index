# AGENTS.md: Vector-Index

You are working on **Vector-Index**: HNSW vector search built from scratch in C++20, with SIMD distance kernels, int8 quantization, mmap persistence, concurrent and filtered search and Python bindings, benchmarked against hnswlib and FAISS.

This file is the single source of truth for any coding agent (Claude Code, Codex, Gemini, DeepSeek, Cursor). Tool-specific files only point here.

## Read first, every session

1. `docs/PROGRESS.md`: current task, what's done, what's next, open questions.
2. The active task file in `docs/tasks/`. PROGRESS.md lists the active tasks; yours is the one your branch is named after (`task/<id>-<slug>`).
3. The `SPEC.md` sections that task references, plus any ADRs in `docs/adr/` it lists.

Do not write code until you have read these three.

## Commands

| Task | Command |
|---|---|
| Install | `make setup` (checks the C++ toolchain, configures CMake, `uv sync` in `bench/`) |
| Build | `make build` (debug + ASan/UBSan, in `build/dev`) · `make release` (optimised, in `build/release`) |
| Download datasets | `make data` (SIFT1M, siftsmall, GloVe-100 into `data/`, gitignored) |
| Format | `make fmt` |
| Lint | `make lint` (clang-format check, clang-tidy with warnings as errors, ruff in `bench/`) |
| All tests | `make test` (ASan + UBSan build, then the Release build; includes recall regression on the 10K subset) |
| Fast tests | `make test-fast` (ASan + UBSan build only) |
| Race check | `make test-tsan` (ThreadSanitizer build; required for any concurrency change) |
| Python bindings | `make py` (nanobind; editable install in `python/`) |
| Python tests | `make test-py` (rebuilds the bindings, then pytest; `make test` runs it too) |
| Benchmark (local) | `make bench DATASET=sift1m` (**ask first; long-running**) |
| Benchmark (cloud, c7i + c7g) | `python3 bench/cloud.py run --grid <grid> --dataset <dataset>` → creates, runs, collects, destroys (**always ask; costs money**; see `docs/runbooks/cloud-bench.md`) · `make infra-check` checks `infra/` without AWS |
| Kernel micro-benchmarks | `make bench-kernels` (under a minute; needs a quiet machine; writes `bench/results/`) |
| Perf gate | `make perf` (callgrind instruction counts; Linux only, runs in CI) |
| Sweep one config | `make release && build/release/vindex-bench --dataset siftsmall --m 16 --ef-construction 200` |

Infrastructure standards (OIDC, no NAT, SSM-only access, budgets, tagging) are in `docs/CONVENTIONS.md` → Infrastructure baseline. Follow them for anything under `infra/`.

## Repo map

```
include/vindex/   public headers (index.hpp is the public API)
src/
  graph/      layers, neighbour lists, insert, search, selection heuristic
  storage/    contiguous aligned vector storage (f32, int8)
  distance/   scalar, AVX2, AVX-512, NEON kernels (one .cpp per target) + runtime dispatch (raw pointers + intrinsics allowed)
  quant/      int8 scalar quantizer, re-rank
  persist/    save/load, mmap (raw pointers allowed)
  filter/     tag index, filters and the planner (scan or traversal)
  data/       fvecs/ivecs/HDF5 loaders, ground truth, recall@k
tools/vindex_bench.cpp   CLI: load dataset, build, sweep ef, write JSON (used by bench/)
tests/        GoogleTest + RapidCheck tests
benchmarks/   Google Benchmark micro-benchmarks
fuzz/         libFuzzer targets (from M8)
cmake/        dependency pins (FetchContent)
python/       nanobind bindings, wheel settings
examples/     rag_demo.py and its question set
server/       HTTP server: collections, WAL, snapshots (local + S3), recovery (from M11)
scripts/      fetch_data.sh and helpers
infra/        AWS CDK (TypeScript): BenchStack (c7i + c7g), optional ServerStack
bench/        Python harness: hnswlib + FAISS comparison, sweeps, plots; bench/results/ written by scripts only
data/         datasets (gitignored, created by `make data`)
docs/         SPEC, ADRs, tasks, progress, prompts
```

## How we work

- **One task per worktree.** Work only on the task your branch is named after. Don't build ahead; put ideas under "Later" in PROGRESS.md.
- **Plan before code.** Propose a plan (files to touch, approach, tests, risks) and wait for approval, unless the human says "go".
- **Accepted ADRs are binding.** If the code seems to need a different decision, stop and say so. Never silently diverge.
- **Small commits** with clear messages, e.g. `feat(graph): flat layer-0 neighbour blocks`. Work on a branch `task/<id>-<slug>`. **Never push**; the human pushes. No AI attribution lines in commits or PRs.
- **Tests ship with the code.** A bug fix starts with a failing test.
- **Dependencies:** no new dependency without one line saying why and what the alternative was.
- **No paid API calls in tests.** Use mocks or recorded fixtures. Real calls only through `make eval` / `make bench`, and only with explicit human approval.
- **Numbers are sacred.** Never edit files in `bench/results/`. Never invent, round up or "estimate" a number in README or docs; copy it from a results file and cite the file.
- **Secrets:** never read, print or commit `.env` or keys.
- **When blocked or unsure:** stop and ask, offering 2-3 concrete options. Don't guess.

### Parallel worktrees

Several sessions may work at once, each in its own git worktree and branch.

- Stay in your own worktree. Never edit, build in or switch branches in another one.
- **Don't edit `docs/PROGRESS.md` on a task branch** while other tasks are active, whatever a workflow prompt says. Write to `docs/progress/<milestone>/` (ideas for "Later" go in its `review.md`); PROGRESS.md is updated after the merge.
- **One benchmark at a time, on a quiet machine.** Ask the human to pause the other sessions first. Never commit timings taken while another session was building or testing.
- New ADR numbers: M7 uses 0004, M10 uses 0013, M12 uses 0014. Ask before taking another.
- If your task needs a change in code another active task owns, stop and ask.
- Before the PR, merge `origin/main` into your branch and rerun the checks.

## Definition of done (every task)

- [ ] Every acceptance criterion in the task file is met
- [ ] `make lint` and `make test` pass
- [ ] New or changed behaviour has tests, including failure paths
- [ ] `docs/PROGRESS.md` updated: done, next, decisions, open questions (after the merge, if other tasks are active)
- [ ] A short summary for the human: what changed, why, and what to review closely

## Project-specific rules

- **Correctness before speed.** Every optimisation shows recall unchanged on the 10K test subset and includes a Google Benchmark or harness before/after.
- **Raw pointers, pointer arithmetic, `reinterpret_cast` and intrinsics only in `src/distance/` and `src/persist/`.** Every such block has a `// SAFETY:` comment stating the invariant it relies on (length, alignment, lifetime). One exception: the helper in `python/` that turns a NumPy array into a `std::span` (ADR 0013). clang-tidy enforces the restriction everywhere else; those two directories have their own `.clang-tidy` that relaxes it. Every SIMD kernel has a property test against the scalar version.
- **Modern C++ only.** C++20. No raw `new`/`delete` (RAII and `std::unique_ptr`); `std::span` for views over buffers; no C-style casts; `const` by default. Follow the accepted C++ conventions ADR (0011) for error handling.
- **Sanitizers are not optional.** `make test` runs everything under ASan + UBSan. Any change touching threads, atomics or locks must also pass `make test-tsan`. Never silence a sanitizer report; fix the cause.
- **No `-march=native`.** SIMD targets are chosen per translation unit and dispatched at runtime, so binaries run on any CPU of the architecture.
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

In Claude Code these are slash commands (`/task M2`). In Codex, explicitly invoke
`$task M5`, `$milestone M5`, `$review`, `$adr <topic>`, `$explain <module>`,
`$bench <name>` or `$wrap`. Other tools can follow the prompt file directly.

### Codex setup

Start a fresh Codex session in this trusted repository. Use `/hooks` to review
and trust both project hooks after installation or definition changes.
The formatter handles `apply_patch` edits on a best-effort basis. The Stop hook
runs `make test-fast` for pending code changes, including pre-existing changes.
Fix failures and report anything unresolved even when the retry limit is reached.
Run `python3 tests/test_codex_hooks.py` (Python 3.11+) to check the hooks.

The reviewer must never edit files. The test-writer may edit only tests.
Both inherit session permissions. These role limits, secret protection and
the ban on editing benchmark results depend on instructions. Command rules
cover specific prefixes only. Keep normal sandbox approvals in place.
Ask before data downloads, curl, CDK deployments and benchmarks. Never run
`git push`, `git reset --hard`, `rm -rf` or CDK destroy.
