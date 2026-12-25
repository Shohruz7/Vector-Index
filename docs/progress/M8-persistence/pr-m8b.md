# M8b: open an index without reading its vectors

## Summary
`Index::open_mmap(path)` leaves the f32 vectors in the file, so an index starts sooner. Python gets `save` and `load`. SIFT1M start-up times are measured.

**Also fixes data loss that M8a left in `main`:** `save()` emptied a leftover `<path>.tmp`. If an int8 index had been opened from that file, the process crashed and the vectors were lost. `save()` now creates a new file every time.

## Changes
- `Index::open_mmap()`: read-only; checks everything except the f32 rows. The search takes any source of rows.
- `save()` refuses to write mapped rows that no longer match their checksum.
- Python: `Index.save(path)`, `Index.load(path, mmap=False)`, `IoError`, `FormatError`.
- `vindex-bench --save-index`, `--open-index`, `--open-mode`; `bench/startup.py`, with a siftsmall smoke run in CI.
- The fuzz target opens every input both ways.

The file format is unchanged (version 1). No new dependencies.

## Results
SIFT1M on a Mac, indicative, from `bench/results/startup-sift1m-20261225-1ebbf82.json`: with a cold cache the first f32 result comes after 0.578 s with `open_mmap()` and 1.160 s with `load()`. The first 1,000 queries are then slower (1.013 s against 0.094 s), so `load()` finishes those first. The full table is in `results.md`.

## How it was tested
See `results.md` in this folder.

**Not tested:** survival of a power cut; a disk read error on a mapped file.

## Acceptance criteria
`docs/tasks/M8.md`, M8b part: all ticked except "`make lint` and `make test` pass in CI", which needs this PR.

## Review closely
See "M8b: review notes" in `review.md`.

## After merging
- Update `docs/PROGRESS.md`: M8 done, M9 or M11 next.
