# M12a: what was built (cloud benchmark infrastructure)

Branch `task/M12-cloud-infra` · task file `docs/tasks/M12.md` · ADR 0014 (new), 0010 · status: **M12a merged (PR #13, 2026-12-23), nothing deployed**. M12b (first deploy and final runs) waits for M7.

## The pieces
| Piece | Where | What it does |
|---|---|---|
| Kept stack | `infra/lib/bench-base-stack.ts` | Private bucket, $30 budget, email alerts |
| Run stack | `infra/lib/bench-stack.ts` | Public subnet with no inbound, two machines that terminate themselves, `run-bench` SSM document |
| Instance script | `infra/scripts/run-bench.sh` | Toolchain, clone, datasets from S3, `sweep.py`, upload, shut down |
| Runner | `bench/cloud.py` | Checks, cost prompt, deploy, wait, collect, teardown; `collect` reconnects |
| Tests | `infra/test/`, `bench/tests/test_cloud.py`, `bench/tests/test_run_bench.py` | Templates and cdk-nag; the runner and the script against fake commands |
| CI | jobs `infra` and `cloud-script` | Infra checks; the real script on x86 and ARM with a directory as the bucket |
| Runbook | `docs/runbooks/cloud-bench.md` | Setup, running, reconnecting, cleaning up |
