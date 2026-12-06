# Workflow: bench (run a benchmark honestly)

Argument: the benchmark name, as defined in SPEC.md and the Makefile.

Resume numbers come from this workflow, so integrity matters more than results.

1. Confirm with the human before anything that costs money (cloud instances, paid API calls). State the expected cost.
2. Check the benchmark script records: git commit, dirty-tree flag, hardware/instance type, CPU model, OS, tool versions, full config, raw results. Fix the script first if not (separate commit).
3. Make sure the working tree is clean and you're on the commit being measured.
4. Run via the `make` target, with warm-up, at least 3 repetitions. Results are written to `bench/results/<name>-<date>.json` by the script.
5. **Never** change benchmark or product code mid-run to improve a number. If you find a bug, stop, report it, fix it in its own commit, and rerun from scratch.
6. Summarise from the JSON only:
   - headline numbers vs. baseline
   - comparison to the previous run of the same benchmark
   - anomalies (variance, errors, warm-up effects)
7. Update `docs/benchmarks.md` (numbers copied exactly, with the results file path) and the "Resume numbers" table in PROGRESS.md.
8. Never edit files in `bench/results/`.
