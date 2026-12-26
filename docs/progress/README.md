# Progress log

One folder per milestone. Each folder has the same four files:
- `summary.md`: what was built, where it lives, and the acceptance-criteria checklist
- `decisions.md`: choices made during the task and why
- `results.md`: measured numbers, each copied from a file in `bench/results/`
- `review.md`: what to read closely, open questions and deferred ideas

The live dashboard (current task, next steps, resume numbers) is `docs/PROGRESS.md`.

| Milestone | Status | Folder |
|---|---|---|
| M1: loaders, brute force, recall harness | ✅ merged (PRs #1, #2) | [M1-loaders-bruteforce/](M1-loaders-bruteforce/) |
| M2: single-thread HNSW (scalar) | ✅ merged (PR #3) | [M2-hnsw/](M2-hnsw/) |
| M3: comparison harness + SIFT1M run | ✅ M3a merged (PR #5) · M3b done (PR pending) | [M3-comparison-harness/](M3-comparison-harness/) |
| M4: ablations (layout, visited set, prefetch, counters) | ✅ done (M4b indicative; citable run in M12) | [M4-ablations/](M4-ablations/) |
| M5: SIMD kernels, dispatch, callgrind gate | ✅ merged (PR #10) | [M5-simd/](M5-simd/) |
| M6: parallel build, search during insert | ✅ merged (PR #11) | [M6-concurrency/](M6-concurrency/) |
| M7: int8 quantization and re-rank | ✅ merged (PR #15) | [M7-quantization/](M7-quantization/) |
| M8: persistence | ✅ merged (PRs #21, #22) | [M8-persistence/](M8-persistence/) |
| M9: deletes and filtered search | M9a done on its branch; M9b next | [M9-deletes-filters/](M9-deletes-filters/) |
| M10: Python bindings, wheels, RAG demo | ✅ merged (PR #17) | [M10-python-bindings/](M10-python-bindings/) |
| M11: server, log and snapshots | M11a done on its branch, except the start-up measurement; M11b next | [M11-server/](M11-server/) |
| M12: cloud benchmarks on AWS | M12a ✅ merged (PR #13); M12b scripts merged (PR #16); no cloud results yet | [M12-cloud-infra/](M12-cloud-infra/) |
