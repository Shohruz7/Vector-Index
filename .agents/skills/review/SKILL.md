---
name: review
description: "Review the current branch diff against the task, SPEC and ADRs. Findings only, no edits."
---

Delegate the review to the `reviewer` subagent with fresh context. Have it follow `docs/prompts/review.md` from the repository root and return its findings without editing files.
