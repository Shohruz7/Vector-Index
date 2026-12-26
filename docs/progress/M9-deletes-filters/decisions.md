# M9a: decisions

The main ones are in [ADR 0005](../../adr/0005-delete-strategy.md) and [ADR 0007, Amendment 1](../../adr/0007-on-disk-format.md).

- **M9 has two parts** (human, 2026-12-25). The SIFT1M filter benchmark (§12.5) is deferred.
- **`removed()` is its own accessor,** not a field of `IndexStats`: Python and M11 read it often, and `stats()` walks every node.
- **`level_counts` still counts removed vectors,** because they are still in the graph. It sums to `size + removed()`.
- **`quantize()` ignores removed vectors when it learns its scale** (found in review). A removed outlier would otherwise make every other code coarse.
- **The removal recall test is skipped under TSan:** it uses one thread and took two minutes there. The release build runs it.
- **The version 2 fixtures may change until M9b merges.** Version 1's are frozen.
- **A search repeats if one of its results was removed meanwhile.** The alternatives were to return fewer than `k`, or even nothing, or to keep the vector that was just removed. The counts in `search_with_stats` are those of the last try.

# M9b: decisions

The main ones are in [ADR 0006](../../adr/0006-filter-planner.md) and [ADR 0007, Amendment 1](../../adr/0007-on-disk-format.md).

- **`add_batch()` takes tags** (human, 2026-12-26), one list per row. The number of lists is checked before anything is added.
- **No prepared filter that many queries share.** Building the bitmap turned out to be cheap ([results](results.md)), and a shared one would go out of date with every `add()`.
- **A `std::map` per key and one over the keys** instead of a hash table: files need the tags in a fixed order, and lookups happen once per filter value, not per vector.
- **The budget is part of the accept policy** (`BudgetPolicy`), so a plain search has no extra code. It counts distances on layer 0 only.
- **Tags can't be read back or changed.** Remove the vector and add it again.
- **Python rejects `bool` values.** `True` would silently be the number 1.
