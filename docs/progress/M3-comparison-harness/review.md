# M3a: review

Reviewer subagent on commit 365caf3; all findings below were fixed in 12c07ba except where marked.

## Findings
| # | Severity | Finding | Fix |
|---|---|---|---|
| B1 | blocking | `vindex-bench`'s commit was read from the source tree at run time; a stale or TSan binary would be recorded as the current clean release | `sweep.py` builds it (release preset) before measuring; the binary records `sanitizers`; custom `--vindex-bench` is not citable |
| B2 | blocking | Citability looked only at the invocation that finished the session; a resumed session could mix code states or power sources and look clean | `analyze.py` checks every run's commit, dirtiness and binary, every invocation's power and pinning, and unstable points inside an interpolation |
| S1 | should-fix | Merge/validation errors exited 1 ("rerun to resume"), which loops forever on SSM | exit 4, not resumable; output dir checked writable up front |
| S2 | should-fix | Stage times dropped crashed invocations; hnswlib compiled inside the drift-start timing | times summed from per-unit files; `setup_s` stage before the drift check |
| S3 | should-fix | Rerunning a finished (even drift-flagged) session reused every unit | refused unless `--fresh` |
| S4 | should-fix | Unstable points could define the headline unmarked | marked in the table and listed as a citability reason |
| S5 | should-fix | Linux without `taskset` silently ran unpinned | refuses unless `--no-pin`; macOS pinning taken from the producers |
| S6 | should-fix | hnswlib "shipped" flags were a fixed string, not observed | parsed from setup.py's lines in the build log; always built from source; environment tied to CPU |
| S7 | should-fix | Boundary tests not at the boundary; a tautological fallback test; real argv never tested (`1e-05` broke the C++ parser) | exact-boundary tests; forced fallback through `Index`; real argv parsed; dominated-point test |
| S8 | should-fix | `PROGRESS.md` stale | updated |
| N1–N6 | nits | conversion inside timing, asymmetric drift, stage naming, dataset held in memory, brute-force ignoring HNSW flags, misleading package list | all fixed |

## Read closely
- `bench/sweep.py` `Sweep.run`, `setup`, `merge`: every number in a results file passes through here.
- `bench/analyze.py` `citability` and `qps_at`: what the headline is and when it may be quoted.
- `bench/hnswlib_envs.py` `observed_flags`: depends on hnswlib 0.8.0's exact print lines. A version bump that changes them makes the build fail loudly rather than record wrong flags.

## Open questions
1. M12: the cloud run will likely take 8+ hours per instance; SSM's default command timeout and the $3 budget both need revisiting then.
2. **FAISS is 1.16× faster than vindex at 0.95 on this Mac** (7,210 vs 6,191 QPS), and reaches slightly higher recall at the same ef. Worth a look in M4 (layout, prefetch) before guessing at a cause.
3. **The 1.77× over hnswlib is mostly hnswlib's scalar ARM loop.** Don't quote it outside the Mac context; the x86 run in M12, after M5's SIMD, is the real comparison.
4. Build is about 1.75× faster than hnswlib at the same parameters (421.5 s vs 740.7 s at M16 efC200), likely the same distance-loop effect.

## Later
- Verify dataset checksums inside `sweep.py` (today `make data` does it; the stage only loads files).
- GloVe in the sweep (needs the C++ HDF5 reader or an fvecs conversion).
