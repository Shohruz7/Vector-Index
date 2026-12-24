# M10: review notes

## Read closely
1. **`view` and `as_array`** (`python/src/bindings.cpp`). The only place outside memory enters the library: dtype, layout, alignment, and why the span stays valid.
2. **`for_each_row`** (same file). The GIL is released only here. Nothing inside may touch a Python object.
3. **`to_numpy`** (same file). Who owns the result memory at each line, also when something throws.

## Reviewer findings (2026-12-23, two rounds)
No memory-safety or GIL bug found. Fixed:
- **The demo's documented command installed an unrelated package.** Its dependency list said `vindex`, which on PyPI is someone else's project. The name is gone from the list and our distribution is now `vindex-hnsw`. The demo did use our build at the time: the other package has no `Index`.
- **Following the documented retry could lose vectors** when several threads used `ids=None`: a "duplicate" id could belong to another thread's row. The docstring now says when a retry is safe.
- Two `parallel_for` bugs would have passed the tests (see [results](results.md)).
- Array errors now name the fix for lists, big-endian arrays, 1-D vectors and `None`.
- A huge `k` gives a clear error, also for an empty batch.
- The README's install steps failed without a virtual environment.

## Known limits
- Writing to an input array from another thread during a call is undefined behaviour. Only a copy could prevent it; the docstring warns.
- Ctrl-C waits for the running call.
- The bindings themselves don't run under TSan, only their worker loop and the C++ index do.
- After a local sanitizer build of the bindings, delete `build/python` before `make py`; CMake remembers the setting.
- `release.yml` checks the tag against the version only after building the wheels. Nothing is published on a mismatch.

## Check on the first CI run
- `python` job, above all the x86 sanitizer entry.
- `release.yml` on the pull request: the macOS runner, and all three wheels on GitHub.
- `make lint` on Ubuntu, which now builds the bindings with gcc and runs clang-tidy on them.
- `bench-harness`: the adapter step.

## Questions for the human
- Is MIT the licence you want, and "Shohruz7" the right name in it? Decide before pushing: the repo is public.
- Is `vindex-hnsw` a good distribution name? Easiest to change before the first release.

## Ideas for later
- `quant` in Python once M7 is merged; `save` and `load` with M8.
- An all-or-nothing C++ `add_batch` with caller-chosen ids, if M11's server needs one (ADR 0013, option A2).
- PyPI publishing.
