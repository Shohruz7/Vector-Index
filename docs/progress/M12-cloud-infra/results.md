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
3. The ablation (`sift1m-ablation`, with scalar and AVX2 kernels): the ADR 0001 defaults and the ADR 0002 AVX-512 check.
4. int8, memory (SPEC §12.3) and build scaling: `--grid extras`.
5. Cache-miss counts: only if these VMs expose the counters.

# M12b: the cloud runs (2026-12-30 and 31, us-east-2)

| Run | Commit | Outcome |
|---|---|---|
| siftsmall trial | ac34693 | failed: SSM refused commands from an `aws login` session; fixed in 814b154 (an operator role) |
| siftsmall trial | 814b154 | valid files; c7i flagged for drift |
| idle machines, 1 h cap | 814b154 | both terminated themselves; the stack deleted cleanly |
| server, siftsmall and SIFT1M | 814b154 | passed |
| deployed `ServerStack` checks | 814b154 | passed |
| ablation, 4 h cap | 814b154 | stopped by the agent: the cap was too short for c7g |
| ablation, 7 h cap | 814b154 | citable on both |
| int8 and build scaling | 2dd1e65 | passed (drift 0.021, 0.023) |
| `sift1m-full`, 20 h cap | 2dd1e65 | both flagged for drift; not rerun (owner's decision) |

The session that launched the full comparison restarted and killed the local runner; the machines were unaffected, and `cloud.py collect` fetched the results and deleted the stack.

**Spend against the estimate.** The bill was not checked. Benchmark time from the result files at the list prices in `docs/tasks/M12b.md` ($0.357/h c7i, $0.290/h c7g), without setup: ablation about $2.76 (estimate $1.30), full comparison about $5.31 (estimate $6).
