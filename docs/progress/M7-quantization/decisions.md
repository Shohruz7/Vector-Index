# M7: decisions

On 2026-12-23 the human gave standing approval to finish M7 without check-ins: the agent approves its own plans and decisions with its recommended option and logs them here. Rows marked **(agent)** were decided that way and are the ones to review.

| Decision | Why | Alternative rejected |
|---|---|---|
| One global scale, symmetric int8×int8, re-rank ([ADR 0004](../../adr/0004-quantization-and-rerank.md), approved by the human) | A scale per dimension makes plain integer distances wrong | Per-dimension weights, f32×int8 |
| Defer f32×int8 (approved by the human) | Gains almost nothing after re-ranking and needs a second kernel set | Both modes now |
| Build in f32, `quantize(path)` once, read-only after (approved by the human) | Same graph for both, so recall changes come only from the codes | Building on codes |
| AVX-512 int8 uses the AVX2 functions, so AVX-512 now also requires AVX2 and FMA | 16-bit multiply-add needs AVX-512BW; we require only F | Requiring BW, or a separate int8 target |
| **(agent)** Checks use at most 3 parallel jobs; lint runs the same clang-tidy, clang-format and ruff commands as `make lint` with `xargs -P 3` | Human's limit; two other sessions share the Mac | `make lint` (one job, slow) |
| **(agent)** M7b plan approved as drafted on Opus ([plan](../../tasks/M7b-plan.md)) | Human's standing approval | Waiting for review |
| **(agent)** `rerank_k` is a 4th argument on new overloads | Existing signatures stay as M10 binds them | A default argument (changes member function types) |
| **(agent)** `quantize(path)` refuses a path that exists (ADR 0004 doesn't say) | Never overwrite a user's file or follow a symlink | Truncating an existing file |
| **(agent)** New `SearchStats::rerank_distances`; `distance_computations` stays graph-only | Keeps its FAISS-comparable meaning | Adding them together |
| **(agent)** Memory report is per component in `Index::memory()`; process memory is measured by `vindex-bench` | RSS belongs to the process | RSS inside the library |
| **(agent)** One reviewer pass and the TSan, Rosetta and perf checks run once over all of M7, not once per half | Same branch, one PR; avoids repeating long runs on a shared Mac | Two passes and two PRs, as M7.md suggests |
| **(agent)** Checked the int8 bench output end to end on a generated 400-vector dataset, not siftsmall | Benchmarks are off limits; this checks the format, and its timings were discarded | No end-to-end check before CI |
| **(agent)** Ran a gcc build, tests and the callgrind gate in a local `ubuntu:24.04` container | CI builds with gcc and `-Werror`; earlier milestones had gcc-only failures | Waiting for CI |
| **(agent)** No separate test-writer pass | Tests were written with each step, and the reviewer's one gap is filled | A second subagent |
| **(agent)** ADR 0004's suggested re-rank depth stays 5k (50) although 20 matched f32 on SIFT1M | One dataset; 50 is margin for harder data and was also fine here | Amend to 2k on one run |
