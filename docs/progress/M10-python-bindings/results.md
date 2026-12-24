# M10: results

No benchmarks were run, so there are no speed numbers. Checks on 2026-12-23, Apple M5; Linux in Docker on the same machine.

| Check | Where | Result |
|---|---|---|
| Same ids as `vindex-bench` on siftsmall at ef 10, 32 and 128; distances within 1e-5 of exact | macOS arm64, Linux aarch64 (gcc 13.3) | pass |
| Harness adapter: same recall@10 as `vindex-bench` at ef 10, 32 and 128 | macOS arm64 | pass |
| macOS wheel in a clean environment, Python 3.12 and 3.14, SIMD and scalar | macOS arm64 | pass |
| Linux wheels through cibuildwheel 4.4.0, with its stable-ABI audit, SIMD and scalar | aarch64 native, x86_64 emulated | pass; the siftsmall test is skipped there because it needs `vindex-bench` |
| pytest with the extension under ASan + UBSan | Linux aarch64, gcc 13.3 | pass |
| Demo: expected file in the top 5 | macOS arm64 | 8 of 8 questions |

**ASan on ARM with gcc** needs `detect_stack_use_after_return=0`: without it, adding 2,000 vectors took 231 s instead of 0.3 s. `ci.yml` already documents this for the C++ tests. The Python sanitizer job runs on x86, where the check stays on.

**Do the tests catch real bugs?** Two deliberate bugs in `parallel_for` (never start a thread; don't stop after an error) passed the first version of the tests. Two tests were added, and each bug now fails one. The no-copy test was tried against a deliberate copy: memory grew by 205 MB instead of 0.5 MB, against a limit of 51 MB.

**The demo's score is fragile.** It is 8 questions, written before the first run. Cutting passages at 150 words instead of 200 makes one miss, and every new document in `docs/progress/` can change the ranking.
