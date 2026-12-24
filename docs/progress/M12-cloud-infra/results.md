# M12a: verification

No benchmark was run and no timing is recorded. Nothing has been deployed and no AWS API has been called.

| Check | Where | Result |
|---|---|---|
| All 11 CI checks on PR #13, commit `c7a67ea`, including `infra` and `cloud-script` on x86 and ARM | GitHub Actions | pass |
| `make lint` and `make test` (221 tests in each of the two builds), branch with `origin/main` merged, 3 jobs | Mac | pass |
| All Python tests in `bench/` (269) | Mac | pass |
| `make infra-check` (lint, types, 17 tests, synth with cdk-nag) | Mac | pass |
| `bench/cloud.py` and `run-bench.sh` against fake commands (57 tests) | Mac | pass |
| `run-bench.sh` end to end, real toolchain, siftsmall smoke grid, directory as the bucket | Ubuntu 24.04 arm64 container, commit `ee930bc` | pass: exit 0, `git_dirty: false`, AWS CLI runs |
| clang builds vindex and hnswlib | arm64 containers | yes (results file; `.comment` of the hnswlib `.so`) |

## Not verified
- Anything real on AWS: permissions, boot, user data, the per-boot time cap, SSM delivery and output, self-termination, deleting the stack afterwards, the AMI parameters, the vCPU quota call.
- Instance prices: from third-party pages.

## Benchmarks needed (M12b, after M7, each needs your approval)
1. siftsmall smoke on both machines, `--max-hours 2` (first real run); then idle machines with a 1-hour cap, to see the cap terminate them (runbook, "Testing the time cap").
2. Full SIFT1M grid on both (`sift1m-full`): the headline ratio against hnswlib.
3. The ablation (`sift1m-ablation`, plus `{"kernel": "scalar"}`): the ADR 0001 defaults and the ADR 0002 AVX-512 check.
4. int8 and memory results (SPEC §12.3), once M7's harness support exists.
5. Build scaling and cache-miss counts: neither goes through `sweep.py` yet.
