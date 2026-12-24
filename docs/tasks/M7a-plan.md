# M7a implementation plan: int8 kernels, quantizer, search over codes

Status: approved 2026-12-23

For the session that implements it. Read `AGENTS.md`, [`M7.md`](M7.md) and ADRs [0002](../adr/0002-simd-strategy.md) and [0004](../adr/0004-quantization-and-rerank.md) first. This plan covers M7a only.

**Result:** the graph can search a `Matrix<std::int8_t>` of codes, proven correct. Everything is internal: `include/vindex/` does not change, and there is no `quantize()` yet. The public API, lifecycle, mapped file and re-rank arrive together in M7b, so no release has a half-working mode.

## Rules for every step
- Run `make lint && make test-fast`, then commit. No AI attribution lines. Never push.
- f32 behaviour must not change. `RecallHnswSiftsmall` checks an exact graph digest and recall 0.969; if either fails, the code is wrong, not the test.
- If something here doesn't fit the code, stop and ask.

## Step 1: int8 kernels
Commit: `feat(distance): int8 kernels for scalar, NEON and AVX2`

**`src/distance/kernels.hpp`**
```cpp
/// Reads exactly n codes from each pointer; no alignment requirement.
/// Preconditions: every code is in [-127, 127] and n <= max_i8_dims, so the sum fits in int32.
using KernelI8Fn = std::int32_t (*)(const std::int8_t* a, const std::int8_t* b, std::size_t n) noexcept;
inline constexpr std::size_t max_i8_dims = 33'286;  // n * 254^2 <= 2^31 - 1

struct Kernels { /* existing fields */ KernelI8Fn l2_sq_i8; KernelI8Fn dot_i8; };
```
On x86-64 it also declares `avx2_l2_sq_i8` and `avx2_dot_i8` as ordinary functions with external linkage (not inline), so the AVX-512 table can use them. Don't read them out of `avx2_kernels`: that would make the AVX-512 table depend on initialisation order.

**Kernels.** All sums are integers, so every kernel must equal scalar exactly.

| File | L2² | Dot | Main loop, then tail |
|---|---|---|---|
| `scalar.cpp` | widen to `int32_t`, subtract, square, add | widen, multiply, add | plain loop |
| `neon.cpp` | `vabdq_s8` read as `u8` (up to 254), `vmull_u8` low and high, `vpadalq_u16` | `vmull_s8` low and high, `vpadalq_s16` | 32 codes with 4 accumulators, then 16, then scalar |
| `avx2.cpp` | `_mm256_cvtepi8_epi16` both, `_mm256_sub_epi16`, `_mm256_madd_epi16(d, d)` | widen both, `_mm256_madd_epi16(a, b)` | 64 codes with 4 accumulators, then 16, then scalar |
| `avx512.cpp` | no new code: the table points at the AVX2 functions | same | |

- Don't use `_mm256_maddubs_epi16`: it saturates.
- Every kernel pair gets a `// SAFETY:` comment, as the f32 ones have.

**`dispatch.cpp`:** `can_run(avx512)` becomes `avx512f && avx2 && fma`, because that table now runs code from `avx2.cpp`.

**`distance.hpp`:** three overloads for `std::span<const std::int8_t>`:
- `std::int32_t l2_sq(a, b)` and `std::int32_t dot(a, b)`: assert equal sizes and `size <= max_i8_dims`.
- `float distance(metric, a, b)`: "code units", smaller is closer. L2 gives `float(l2_sq)`; inner product and cosine both give `-float(dot)`. The quantizer converts to real distances.

**Tests**
- `kernels_test.cpp`, inside the existing `KernelTest` fixture (CI's SDE filter `*KernelTest*avx512` then picks them up):
  - property: equals scalar and an `int64_t` reference exactly for dims 1..=1024, codes in [-127, 127]; symmetric; `l2_sq(a, a) == 0`;
  - lengths 0..=130 at offsets 0..3 on exact-size heap buffers;
  - the guard-page test, repeated for int8;
  - extremes at `max_i8_dims`: all 127 vs. all -127 gives L2 2,147,479,576 and dot -536,869,894.
- `dispatch_test.cpp`: AVX-512F without AVX2 selects scalar; without FMA selects scalar.

**`benchmarks/distance_bench.cpp`:** make `run` a template on the element type and register `l2_sq_i8/<kernel>` and `dot_i8/<kernel>`. Base values reach 100, which fits. Compile it, but **don't run it**: that writes `bench/results/` and needs approval (M7b).

**ADR 0002:** one line saying the AVX-512 table uses the AVX2 int8 functions, because 16-bit multiply-add needs AVX-512BW and we require only F.

## Step 2: quantizer
Commit: `feat(quant): global-scale int8 quantizer`

New `src/quant/scalar_quantizer.{hpp,cpp}` and `tests/quantizer_test.cpp`; add both `.cpp` files to `CMakeLists.txt`.
```cpp
namespace vindex::quant {
class ScalarQuantizer {
 public:
  /// Learns the scale from the first `count` rows (an index's Matrix has unused capacity rows).
  /// Throws InvalidArgument if count == 0, count > rows.rows() or dims > distance::max_i8_dims.
  [[nodiscard]] static ScalarQuantizer train(Metric metric, const Matrix<float>& rows, std::size_t count);
  /// Clamps to [-127, 127]. Precondition (asserted): equal sizes, finite input.
  void encode(std::span<const float> v, std::span<std::int8_t> out) const noexcept;
  /// Approximate real distance from a distance in code units (distance::distance on codes).
  [[nodiscard]] float to_metric(float code_distance) const noexcept;
  [[nodiscard]] float scale() const noexcept;
  [[nodiscard]] float offset() const noexcept;
};
}
```
- L2: `scale = (max - min) / 254`, `offset = (min + max) / 2`. This is ADR 0004's min..max mapping written around the midpoint.
- Inner product and cosine: `scale = max|x| / 127`, `offset = 0`.
- If the scale is 0 (constant data, or a range so small it underflows), use 1.
- `encode`: compute `(x - offset) / scale` in `double`, clamp, `std::round`, then cast. Clamping first keeps an out-of-range query from overflowing the cast.
- `to_metric`: `d * scale²`, plus 1 for cosine.
- Cosine rows and queries are already normalised by the caller, as everywhere else.
- Only spans here: raw pointers aren't allowed in `src/quant/`.

**Tests**
- Known values for each metric; min maps to -127 and max to 127 for L2.
- Constant, all-zero, all-negative and single-row data; `count` smaller than `rows()` ignores the rest.
- Out-of-range and very large finite values clamp.
- Property: inside the trained range, `|decode(encode(x)) - x| <= scale / 2`, plus a small float tolerance. The test decodes with `code * scale + offset`; no `decode` in the library, because nothing else needs it.
- Each `InvalidArgument` case, including 33,287 dims.

## Step 3: search over codes
Commit: `feat(graph): search a matrix of int8 codes`

**`src/graph/hnsw.hpp`**
- `search`: keep both existing f32 signatures working for all callers.
  - The three-argument-plus-matrix `search()` stays a non-template member for `float`, so it is still compiled once in `hnsw.cpp`. Add a non-template overload taking `std::span<const std::int8_t>` and `const Matrix<std::int8_t>&`.
  - The counting one becomes `template <class T, SearchStatsPolicy Stats> search(std::type_identity_t<std::span<const T>> q, ..., const Matrix<T>& vectors, Stats&)`. `type_identity_t` lets callers keep passing a `std::vector<float>`; `T` comes from the matrix.
- `greedy`, `search_layer` and `dist_to` become templates on `T`.
- `link`, `reserve_parent`, `add_link` and `node_dist` stay f32.

**`src/graph/policies.hpp`, `src/distance/prefetch.hpp`:** the hooks and `prefetch_row` take `const Matrix<T>&`. The concept checks `float` and `std::int8_t`.

`IndexCore` and `Index` don't change.

**Tests:** new `tests/code_search_test.cpp`
- Property, using `gen_case()` from `hnsw_case.hpp` (all metrics, many ties): build on f32, encode, then `search(codes, k, ef = n)` equals a sort of every `(distance::distance(metric, q, code), id)` pair.
- Counting and plain search return the same results on codes, and all three prefetch policies agree.
- Empty graph returns nothing.
- Real-valued clustered data (2,000 x 32, fixed seed) for inner product and cosine: the exact f32 top 10 is found within the code search's top 50 at `ef = 200`, average recall >= 0.99. Run it in optimised builds only if it takes more than a few seconds under ASan.

**`tests/recall_hnsw_siftsmall_test.cpp`:** in `RecallAt10AtLeast095`, after the existing checks, encode the stored vectors and search the same graph with codes. Print recall@10 at every `ef`, and assert:
- recall@10 >= 0.97 at `ef = 64`, without re-ranking (exact search over codes reaches 0.991, so this leaves room for graph error);
- at `ef = 64`, the true top 10 is inside the code search's top 50 for at least 0.99 on average (what M7b's re-rank depends on).

If either fails, **stop and report the numbers**. Don't lower a threshold: it would mean ADR 0004 needs another look.

## Step 4: verify and wrap
1. `make lint && make test && make test-tsan`.
2. Test the AVX2 kernel on the Mac through Rosetta, as in [`M5.md`](M5.md), risk 7. AVX-512 and the weak-symbol check run only in CI.
3. If Docker is available, run `make perf` in it; otherwise CI's `perf.yml` decides. The f32 path must stay within 5%.
4. Run the `reviewer` subagent on the diff and fix blocking findings.
5. Write `docs/progress/M7-quantization/` (summary, decisions, results, review) for this half, and tick M7a's boxes in `M7.md`. Boxes that need CI stay open until it has run. Don't edit `PROGRESS.md`.
6. Merge `origin/main`, rerun the checks, and tell the human the branch is ready to push.

## Risks
| Risk | Early check |
|---|---|
| Templates change how the f32 search is inlined, and it slows down | callgrind gate; keep the f32 `search()` non-template as described |
| Integer distances above 2²⁴ round when converted to `float`, creating ties | harmless: ties break by id, and the property test uses the same conversion |
| A code of -128 breaks the overflow bound | `encode` can't produce it (clamp); the kernel contract says so |
| `clang-tidy` takes longer with more instantiations | compare the CI lint time with the last run |

## Not in M7a
`quantize()`, `rerank_k`, mapped file, memory report, `vindex-bench` options, any benchmark run, any change in `include/vindex/`.
