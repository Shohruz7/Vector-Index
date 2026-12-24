# M12a: cloud benchmark infrastructure (nothing deployed)

## Summary
One command runs a `sweep.py` session on a c7i.2xlarge and a c7g.2xlarge, brings the results back unedited and removes the machines. **Code and tests only: nothing has been deployed and no AWS API has been called.** The first deploy and the final runs are M12b, after M7.

## Changes
- `infra/` (CDK, TypeScript): `BenchBaseStack` (bucket, $30 budget, email alerts), `BenchStack` (two machines that terminate themselves, `run-bench` SSM document), and the instance script.
- `bench/cloud.py`: checks, cost prompt, deploy, wait, collect, teardown; `collect` reconnects.
- CI: job `infra`; job `cloud-script` runs the real instance script on x86 and ARM with a directory as the bucket.
- ADR 0014 (with Amendment 1), task file, runbook, SPEC §8.1 (two stacks, about $10 per full session instead of $3).
- New dev dependencies, all under `infra/`: `aws-cdk`, `aws-cdk-lib`, `constructs` (CONVENTIONS asks for CDK), `cdk-nag` (required there), TypeScript 6, `@types/node`, eslint, typescript-eslint, prettier. Node runs the tests, so no jest or ts-node.
- `.claude/settings.json`: added `ask` rules for CDK bootstrap, `make bench-base` and `cloud.py`.

## How it was tested
See `results.md` in this folder. In short: template tests and cdk-nag; `cloud.py` and the script against fake commands; the script end to end in an arm64 Ubuntu 24.04 container.

On the Mac, with `origin/main` merged: `make lint`, `make test` (221 of 221 in both builds), `make infra-check` and all 269 Python tests pass. `make test-tsan` was not run: no C++ changed.

**Not tested:** the two new CI jobs (first run on this PR), the x86 path of the script, and everything that needs real AWS.

## Acceptance criteria
`docs/tasks/M12.md`: all ticked except the two that need CI ("the real instance script in CI" and "`make lint` and `make test` pass in CI").

## Review closely
1. The teardown decision: `Cloud.finish_run` and `Cloud.collect` in `bench/cloud.py`.
2. `finish()` and `sweep()` in `infra/scripts/run-bench.sh`.
3. The role and SSM document in `infra/lib/bench-stack.ts`.
4. ADR 0014, Amendment 1: the cases where the runner does **not** tear down.

## After merging
Update `docs/PROGRESS.md` (not edited here because other tasks are active): M12a done; M12b waits for M7; decision log: ADR 0014.
