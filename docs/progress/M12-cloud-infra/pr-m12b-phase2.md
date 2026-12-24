# M12b phase 2: kernel choice, AVX2 row, int8 and build scaling on the cloud

## Summary
The code that the final AWS runs still needed. Nothing has been deployed and no benchmark was run.

## Changes
- **`VINDEX_KERNEL=<name>`** picks a distance kernel the CPU supports. The library ignores a name it can't use; `vindex-bench` stops with an error, so a result is never mislabelled.
- **AVX2 row** in the SIFT1M ablation, on x86 only (25 units on c7i, 22 on c7g). The merge fails if a unit ran on the wrong kernel, or if the default already ran on a compared one.
- **`bench/extras.py`:** int8 with re-ranking, then builds with 2, 4, 8 and 1 threads, between two drift reference points. One results file of the new schema kind `extras`.
- **`cloud.py run --grid extras`** runs it on both machines. The CDK stacks are unchanged; the embedded instance script is not.
- The `cloud-script` CI job also runs the extras, on x86 and ARM.
- `perf_gate.py` and `extras.py` now ignore stray kernel settings, through one helper shared with `sweep.py`.

## How it was tested
On the Mac, with M7 and M10 merged in: `make lint`, `make test`, `make infra-check` and all `bench/` tests. `extras.py` ran end to end on siftsmall. The reviewer's findings are fixed (`review.md`).

**Not tested:** AVX2 against AVX-512 on one real machine, SIFT1M through `extras.py`, and anything on AWS.

## Review closely
1. ADR 0010, Amendment 5: when an `extras` file may be quoted.
2. `select_target` in `src/distance/dispatch.cpp` and `check_kernel_request` in `tools/bench_run.cpp`.
3. The kernel checks in `Sweep.merge` (`bench/sweep.py`).

## Acceptance criteria
`docs/tasks/M12b.md`, phase 2: the code criteria wait for CI. The measured ones (ablation, defaults, AVX-512 against AVX2) wait for the AWS runs.
