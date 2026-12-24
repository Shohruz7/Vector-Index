# M12a: review notes

## Read closely
1. **The teardown decision**, `Cloud.finish_run` and `Cloud.collect` in `bench/cloud.py`. A wrong choice deletes paid measurements or leaves machines billing.
2. **`finish()` and `sweep()`** in `infra/scripts/run-bench.sh`: what is uploaded, when the machine stays up, how the time cap is kept.
3. **The role and the SSM document** in `infra/lib/bench-stack.ts`: the only permissions the machines have, and the only values that reach the shell.

## Reviewer findings (2026-12-23)
No problem found in the role's permissions or in the `--exclusively` deploys with the cross-stack export. Fixed, each with a test unless noted:
- blocking: `collect` of a run whose deploy failed could destroy a later run's machines;
- blocking: Ctrl-C or an error could destroy the machine holding the only copy of a result;
- hitting the time cap lost the session's logs;
- a failure before the AWS CLI was installed left no log anywhere (SSM output is now saved);
- long output could truncate away the line that protects a stuck result (no test: it depends on SSM's truncation);
- the time cap did not survive a reboot;
- losing contact before any command was sent left idle machines until the cap;
- an uncommitted grid file passed the checks;
- a download error mentioning "404" anywhere counted as "not there" (no separate test); an old archive in the bucket was reused.

## Later
- The `ask` rule for `cloud.py` in `.claude/settings.json` (see decisions).
- The CDK CLI warns that 86 feature flags are unset; they were left at their defaults.

## M12b phase 2 (2026-12-24)
Reviewer subagent on `git diff origin/main...HEAD`: no blocking findings, 5 should-fix, 5 nits. All fixed.
- **Not citable:** extras had no drift check and ADR 0010 didn't cover them. Drift check added; Amendment 5 added (approved 2026-12-24).
- **Tie-aware recall lost** for every extras point: now computed on the machine from the ids.
- **Stray `VINDEX_KERNEL`** reached `extras.py` and `perf_gate.py`: both now use one shared helper with `sweep.py`.
- **Schema** accepted any document inside an extras file: now only runs, with the same commit and dirty flag.
- Nits: runbook order, task wording, output directory checked before measuring, SMT sibling recorded, an AVX2 process test on x86.

Found while writing the code: `cloud.py` would have refused an extras file by name, then crashed looking for its drift check.
