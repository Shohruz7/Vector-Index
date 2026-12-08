---
name: review
description: "Review the current branch diff against the task, SPEC and ADRs. Findings only, no edits."
disable-model-invocation: true
---

Follow `docs/prompts/review.md` exactly. It is the source of truth for this workflow and is shared with other coding agents.

Run the review through the `reviewer` subagent so it starts with a fresh context.
