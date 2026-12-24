# M12a: decisions

The design is ADR 0014. These are the smaller choices, with why.

## Approved by the human
- **Budget about $10 per full session, two stacks, us-east-1, ADR 0014 and the plan** (2026-12-23). The full grid takes hours per machine, so SPEC §8.1's $3 was unlikely to hold.
- **Later, standing approval to take the recommended option without asking** (2026-12-23). Everything below was decided that way.

## Taken without asking
- **ARM runner in the `cloud-script` job** (recommended, not in the plan). Without it, an ARM setup problem would first show on the paid c7g machine.
- **No `tsx` or `jest`.** Node runs the CDK's TypeScript and tests itself. TypeScript is 6.0, because typescript-eslint doesn't support 7.
- **Strong cross-stack references**, set explicitly: the bucket can't be removed while the machines refer to it.
- **`httpTokens: REQUIRED`** instead of `requireImdsv2`, which adds a launch template for the same effect.
- **`cdk deploy --require-approval never`** inside `cloud.py`: it has already shown the plan and cost and required a typed `yes`, and the templates are tested.
- **A machine holding the only copy of a result is not destroyed.** `status.json` gained `kept`; the runner also reads the SSM output, in case the status upload failed too. Found while writing `cloud.py`: "tear down after a failed run" would have deleted the result the script stays up to protect.
- **AWS CLI v1 (pinned) through uv** on the machines: Ubuntu 24.04 has no `awscli` package, and v2 isn't on PyPI.
- **`ask` rules added to `.claude/settings.json`** for `cdk bootstrap`, `make bench-base` and `python3 bench/cloud.py`: stricter only.
- **The end-to-end run in a local container counts as a test, not a benchmark.** It is the siftsmall smoke grid that CI runs. No timing from it is recorded or quoted.
- **`docs/PROGRESS.md` and `docs/progress/README.md` not edited:** other tasks are active (AGENTS.md). Update them after the merge.
- **The first `make test-fast` of this session ran with default build parallelism,** before the limit of 3 jobs was given.
- **ADR 0014, Amendment 1** (safety rules): approved by me under the standing approval. Read it: it adds cases where the runner does not tear down.
- **All eight review findings fixed, and two of three nits.** Lost contact before any command now tries to tear down, because nothing on the machines would stop them before the cap.
- **Not applied: the reviewer's suggested `ask` rule for any command running `cloud.py`** in `.claude/settings.json`. I don't change permissions on a subagent's suggestion. Yours to decide.
- **Archives in the bucket carry their sha256** and are uploaded again when it differs.
- **The local container runs** used `MAX_HOURS=47` the second time, because Docker reports the VM's uptime, not the container's.
