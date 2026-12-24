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
| Agent | M10b plan accepted ([plan](../../tasks/M10b-plan.md)) | Standing approval |
| Agent | Demo embeddings: fastembed with `BAAI/bge-small-en-v1.5` | Runs locally without PyTorch or an API key; Apache-2.0 library, MIT model |
| Agent | `release.yml` also runs on pull requests that touch packaging files | GitHub offers manual runs only once a workflow is on `main`, so the wheels couldn't be tested before merging |
| Agent | macOS wheels need macOS 14.0 or later | `std::format` needs 13.3 or 13.4 depending on Xcode; 14.0 is clear of both |
| Agent | Harness runs from Python are named `vindex-py` and stay out of `sweep.py` | They can't be mistaken for `vindex-bench` numbers, which stay the only ones used for claims |
| Agent | **Distribution renamed to `vindex-hnsw`**, still imported as `vindex` | PyPI's `vindex` is an unrelated project. The first version of the demo listed that name and downloaded it (see [review](review.md)). `vindex-hnsw` had no release on PyPI on 2026-12-23 |
| Agent | `ids=None` keeps C++'s rule (`len(index)` + row); collisions are documented, not prevented | Reserving ranges needs state the C++ index doesn't have. A collision raises an error, it never overwrites |
| Agent | The demo's passage limit stays at 200 words | Set before the first run. 150 fits the model better but makes one of the 8 questions miss; picking a number to pass the check would make the check meaningless |
| Agent | cibuildwheel pinned by commit, and `release.yml` also runs when `src/` or `include/` change | It builds published binaries; library changes can break the wheels |
| Human | macOS wheel built on `macos-26`, deployment target still 14.0 | AppleClang 17 on `macos-15` hides `std::jthread` |
