# M5: decisions

| Decision | Why | Alternative rejected |
|---|---|---|
| Hand-written intrinsics with runtime dispatch ([ADR 0002](../../adr/0002-simd-strategy.md)) | Two functions; no dependency | Highway, xsimd, `std::experimental::simd` |
| Keep dispatch per distance call although it costs over 5% of a 128-dim call | About 0.3 µs per query; the graph code stays unchanged (approved by the human) | Choosing the kernel once per search |
| int8 kernels move to M7 | Nothing uses them before quantization | Building them now |
| A guard page test besides ASan | Catches reads past the end in every build, including AVX-512 under SDE in Release | ASan alone (gcc may not check masked loads) |
| `VINDEX_REQUIRE_KERNELS` | If SDE fails to attach, the program runs natively, skips the AVX-512 tests and exits 0 | Trusting skips to be noticed |
| Gate builds PR and merge base each time, both with the PR's driver | No baseline to go stale; both sides do the same work | Stored baseline file |
| Gate and sweep fail if the "SIMD" side ran scalar | Otherwise scalar against scalar looks like "no change" | Recording the kernel only |
| `kernel=scalar` refused on glove100 | Kernels round differently on real-valued data, so ids can differ (ADR 0010 Amendment 4) | Letting the merge fail after hours |
| Google Benchmark v1.9.5 | Named in SPEC §6.2; calibrates and repeats for us | Hand-written timing loops |
