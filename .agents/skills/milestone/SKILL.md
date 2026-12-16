---
name: milestone
description: "Plan, then implement, a task from docs/tasks/ after the human approves the plan."
---

Follow `docs/prompts/milestone.md` from the repository root exactly. Use the task ID supplied with `$milestone` as the argument. Ask if missing.

After plan approval, delegate missing tests to `test-writer` and the verification review to `reviewer`. Resolve blocking findings before wrapping.
