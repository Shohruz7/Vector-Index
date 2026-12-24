# M10: decisions

On 2026-12-23 the human gave standing approval for this milestone: the agent approves its own task file, ADRs and plans, takes its recommended option, and logs it here.

| Decided by | Decision | Why |
|---|---|---|
| Human | Rows before a bad one stay added in a batch `add` | No copy of the input, no change to M7's files ([ADR 0013](../../adr/0013-python-bindings.md)) |
| Human | The demo quotes passages, no text generation | No extra setup |
| Human | ADR 0013 accepted, with the raw-pointer exception in `AGENTS.md` | One helper turns NumPy memory into a `std::span` |
| Agent | M10a plan accepted ([plan](../../tasks/M10a-plan.md)) | Standing approval |
| Agent | siftsmall test compares ids with `vindex-bench` and distances with exact NumPy values (relative 1e-5) | `vindex-bench` writes only ids; this avoids changing a C++ tool |
| Agent | MIT licence (**review before pushing**) | Short and widely understood. Apache-2.0 would add a patent grant. Can't be taken back for copies already published |
| Agent | Implementation by a Sonnet subagent; planning, checks and fixes to the plan on Opus | The human's model split, without stopping to switch models |
