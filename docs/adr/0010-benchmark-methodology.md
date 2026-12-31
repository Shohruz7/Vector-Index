# 0010. Benchmark methodology: equal-recall comparison, single-thread headline

Status: accepted
Date: 2026-12-10 (accepted 2026-12-10; amended 2026-12-10 and 2026-12-11, see Amendments)

## Context
M3 produces the project's headline claims (SPEC §12.1): "recall 0.95 at N QPS" and "within X% of hnswlib". The method decides whether those claims are true or flattering. Three libraries are compared: this index (C++, through `vindex-bench`), hnswlib and FAISS `IndexHNSWFlat` (Python harness, native batch search).

These constraints apply to this project:
- **Parameters don't mean the same thing in each library.** `ef` sets the size of the search list, but recall at a given `ef` depends on the graph. Our graph also pins 1–2 of the 32 layer-0 slots per node for the ADR 0012 tree, so we would lose recall at equal `ef` even if we were faster per hop.
- **One developer, and one local machine for M3.** That machine is an Apple M5, with no hard core pinning on macOS and a mix of performance and efficiency cores.
- **The same method must run on AWS later** (M12, SPEC §8.1): an ephemeral c7i.2xlarge (x86, AVX2 + AVX-512) and c7g.2xlarge (Graviton3, NEON) fleet, driven by SSM with no human on the box, and destroyed the same day. Cloud hosts bring their own noise: shared physical hosts, SMT siblings on c7i, turbo that may not be controllable. Whatever M3 builds has to work there unchanged.
- **The comparison is between kernels and algorithms, not schedulers.** Multithreaded batch QPS mostly measures memory bandwidth and the OpenMP runtime. The M1 brute-force run got only 1.43× from 10 threads, cause unmeasured (`docs/progress/M1-loaders-bruteforce/results.md`).
- **Decisions already taken.** hnswlib is reported both as shipped (`-march=native`) and rebuilt portable (`HNSWLIB_NO_NATIVE=1`). Results record id-based recall (the headline) and tie-aware recall (PROGRESS decisions, 2026-12-09).

## Options
1. **Equal parameters.** Run every library at the same `M`, `ef_construction` and `ef`, and compare QPS point by point.
   - Pros: simplest to run and explain.
   - Cons: misleading in both directions. A library that reaches higher recall at a given `ef` looks slower even when it is better on the trade-off curve, and ours is penalised by the pinned tree slots. AGENTS.md already forbids it.
   - Switching later is cheap, since only the analysis changes, but published numbers would have to be retracted.
2. **Run ann-benchmarks itself.** Use its Docker framework and plots.
   - Pros: an outside, recognised method, with tie-aware recall built in.
   - Cons:
     - no C++-binary producer without writing a wrapper;
     - Docker on macOS adds a VM layer to every measurement;
     - it reports throughput from its own Python loop, so our C++ side would be measured differently from how `vindex-bench` measures it;
     - it doesn't record our environment or per-sample data.
   - Switching later is moderate: we can still export to its format.
3. **Our own harness: compare at equal recall on each library's Pareto frontier, with a single-thread headline.** Each library sweeps the SPEC §12.1 grid. QPS is compared at a target recall, read off that library's best trade-off curve.
   - Pros:
     - it's the comparison practitioners actually make ("how fast at the recall I need?");
     - every library gets its best configuration;
     - it reuses the M1 results schema and both producers.
   - Cons: we own the method, so its rules (frontier, interpolation, pinning) must be written down and tested. This ADR does that.
   - Switching later is cheap: the raw points are kept, so any other analysis can be rerun.
4. **Option 3, but with a multithreaded throughput headline.**
   - Pros: bigger numbers, and closer to how a server is used.
   - Cons: dominated by memory bandwidth, the thread runtime and the performance/efficiency-core split on the M5, and not by the code this project is about. It can't be compared across machines without careful pinning.
   - Switching later is cheap: we already report it as a secondary result (SPEC §12.2 covers build scaling).

## Decision
**Option 3.** Equal recall is the only comparison that holds when parameters differ in meaning. A single-thread headline measures the index's own work, which is what the project builds. The rules:

**Headline number**
- **QPS at recall@10 = 0.95, on SIFT1M, single thread.** GloVe-100 (angular) is a secondary result; siftsmall is used only for smoke tests and CI.
- **Frontier.** For each library, pool every measured point (every `M`, `ef_construction` and `ef_search` in the grid) and keep the Pareto-optimal points: no other point has both higher recall and higher QPS.
- **Reading the frontier.** Interpolate between the two frontier points that bracket the target recall, linearly in recall against log₁₀(QPS). **Never extrapolate:** if a library's frontier doesn't reach the target, it is reported as "not reached".
- **What every headline also reports:** the bracketing points, with their parameters and file, and the conservative value (QPS of the first measured point at or above the target).
- **The ratio** is our QPS at 0.95 divided by hnswlib's, against the **shipped** hnswlib build, which is the harder comparison. The ratio against the portable build is reported next to it where the two builds differ (x86). On ARM they run the same code, so the portable build is measured only at the reference configuration as a check (Amendment 1). FAISS is reported but not used in the headline ratio.
- **Same-configuration view.** The `M = 16, ef_construction = 200` curves for every library are plotted as well, so readers can also compare at equal configuration.

**Recall**
- **Id-based recall** (`recall_at_k`), against the dataset's published ground truth. This is the headline.
- **Tie-aware recall** (`recall_at_k_tie_aware`), using ann-benchmarks' definition: a returned id counts if its distance is no more than the distance of the true k-th neighbour plus 1e-3. The harness recomputes every distance in float64 from the base vectors and never trusts the library's returned distances, because the libraries' distance conventions differ.
- Both fields are added to schema v2 in M3.

**Timing (fair to both sides; unchanged from M1)**
- Same machine, same query set in the same order, `k = 10`.
- Each library uses its native batch search with 1 thread: hnswlib `num_threads = 1`, FAISS `omp_set_num_threads(1)`, `vindex-bench --threads 1`.
- QPS excludes loading and build. QPS comes from a batch pass; p50/p99 latency comes from a separate per-query pass.
- Warmup 1, then 3 runs; report the median and keep every sample.
- Build time is recorded separately, single thread.

**Machine discipline**
- **Linux:** every process is pinned to the same core with `taskset -c`.
- **macOS:** hard pinning isn't available, so the measuring thread is marked user-interactive (`QOS_CLASS_USER_INTERACTIVE`), which macOS favours for performance cores. The results file records `pinning: "taskset:<core>"` or `"none (macOS QoS user-interactive)"`.
- Runs happen on AC power with no other heavy work, and the libraries run back to back within one session.
- If a point's spread ((max − min) / median of its QPS samples) is above 10%, the point is rerun, never silently dropped. Its samples stay in the file.

**Cloud runs (AWS, M12)**

M3 builds the harness so that M12 only adds infrastructure:
- **Headless, one command.** The full sweep is a single non-interactive command that takes a commit, a dataset and a grid file, and writes results files. There are no prompts and no plotting on the instance. `bench/cloud.py` runs exactly this command through SSM. Plots are made locally from the committed results.
- **One instance, one session.** Library-versus-library comparisons use only points measured on the same instance in the same session. x86 versus ARM is a separate table comparing our index with itself; it is never used to compare libraries.
- **Pinning on EC2:**
  - Every run is pinned to the same logical CPU with `taskset -c`.
  - On c7i, the vCPUs are SMT siblings, so the pinned CPU's sibling is left idle (nothing else is pinned there, and the box is otherwise idle).
  - c7g has no SMT.
  - Turbo and C-states are disabled if the instance type allows it; otherwise they're recorded as on.
- **Drift check.** At the start and end of each session, each library builds and measures one reference point on **siftsmall** (`M = 16, ef_construction = 200, ef_search = 64`), which takes seconds (Amendment 2). If any library's two values differ by more than 10%, the session is flagged in its results and rerun. This catches noisy neighbours and thermal drift, and it is applied locally too.
- **Environment recorded (schema v2).** Values are never invented; unknown values are `"unknown"`.
  - Cloud values: provider, instance type, region and availability zone, and AMI id. These are read from instance metadata (IMDSv2) at run time, and are `null` on a local machine.
  - Every run: kernel, CPU governor, turbo, SMT, pinning, compiler and build flags.
  - Which distance kernel our runtime dispatch chose (scalar, AVX2, AVX-512 or NEON, from M5).
  - The flags hnswlib was compiled with. On c7i the shipped `-march=native` build can use AVX-512, and the reader must be able to see that.
- **Datasets on the instance** come from the S3 cache and are checked against `scripts/checksums.txt` before any run, as they are locally.
- **Cost is measured, not guessed.** The runner records the elapsed time of each stage (fetch, build, sweep) in its results, so the SPEC §8.1 target of under $3 per full run can be checked against real times.
- **Headline after M12.** Each instance reports its own QPS at 0.95 and its own ratio against hnswlib on that instance. The README headline uses c7i.2xlarge, the more common deployment target, with c7g next to it. The M5 results stay as labelled local results.

**Citability**
- A number may appear in the README, docs or resume only if its results file has `git_dirty: false`, names the CPU model, and comes from a release build.
- Multithreaded and macOS results are always labelled as such.
- Cloud results come back through S3 into `bench/results/` through the runner only, and are never edited by hand.

## Amendments
Amendments 1 and 2 were approved by the human on 2026-12-10, based on probes recorded in `docs/tasks/M3.md` (Risks 1 and 2). Amendment 3 was approved with the M4a plan on 2026-12-11, Amendment 4 with the M5 plan on 2026-12-23, and Amendment 5 on 2026-12-24.

1. **Portable hnswlib on ARM: reference configuration only.**
   - hnswlib's hand-written SIMD is x86 only. On arm64, the shipped and portable builds compile the same plain loop, and measured the same at 100K: builds of 38.1 s and 35.5 s, searches of 199.6 and 199.9 µs per query at ef = 64.
   - So on ARM, the portable build runs only at `M = 16, ef_construction = 200`, to confirm that it matches.
   - Its full grid and its ratio run on x86 (c7i, M12), where the builds really differ (AVX-512 against SSE).
   - Saves about 2.5 h per local SIFT1M session.
2. **The drift check runs on siftsmall.**
   - As first written, the check rebuilt a 1M-point index twice per library, which costs about 1.5 h on SIFT1M.
   - It measures the machine, not the dataset, so a siftsmall reference built and measured at the start and end of the session serves the same purpose in seconds.
3. **Equal-`ef` comparison between proven-identical variants (M4).** Variants of our own graph that return byte-identical ids at every `ef` (checked at merge by `sweep.py`, which fails otherwise) have identical recall, so comparing them at equal `ef` is comparing them at equal recall. This applies only to such variants; libraries are still compared on the frontier at recall 0.95. A variant counts as faster or slower only when the gap exceeds both points' sample spreads and a noise floor: the larger of 0.04 (above M3b's between-run noise of up to 3.1% and its 3.4% median spread) and the default's own change between a run before the variants and a second run after them. With `rounds` > 1 in the grid (added 2026-12-11 after two SIFT1M ablation sessions on the Mac failed the drift check at 1.069 and 0.686), every variant runs once per round, in reversed order on alternate rounds, and is compared with the default of the same round: a verdict then needs every round's ratio on the same side of 1 and a median gap above the 0.04 floor. A session with macOS Low Power Mode on, or unreadable on macOS, for any invocation is not citable.
4. **SIMD on/off is an equal-`ef` comparison on integer data only (M5).** The `kernel=scalar` variant runs the default graph with `VINDEX_KERNEL=scalar` (`VINDEX_FORCE_SCALAR=1` before M12b, same effect), and `kernel=avx2` does the same for AVX2 on x86. On SIFT every L2² distance is exact in float, so all kernels return identical ids and Amendment 3 applies (still checked at merge). On real-valued data such as GloVe, kernels round differently and ids can differ, so `sweep.py` rejects that combination. "Scalar" means our portable C++ compiled for the baseline CPU, which the compiler may itself vectorise.
5. **int8 and build scaling outside a sweep session (M12b).** `bench/extras.py` runs on one machine in one go and writes an `extras` file.
   - It is citable under the same conditions as a session: clean tree, release build, known CPU model, drift not flagged. The drift check is the same siftsmall reference point (vindex only), before and after the steps.
   - The int8 step is pinned like every Linux run. The builds are not pinned, the 1-thread baseline included, because a build pinned to one core cannot scale.
   - Build scaling comes from one build per thread count, so it is always labelled indicative.

### Amendment 6 (M12b, 2026-12-31): one exception, approved by the human
The two `sift1m-full` sessions of 2026-12-31 (`…-c7i.2xlarge-…` and `…-c7g.2xlarge-…`, commit 2dd1e65) were flagged by the drift check. The owner chose not to rerun them and to quote the c7i numbers anyway ("we will skip but still quote", said before c7g had finished). Publishing the c7g numbers the same way, flag beside them, is the agent's reading of that decision; the owner can withdraw it. They stay **not citable**, and every quote says that the drift check flagged them. The rule and its 0.10 limit are unchanged, and this exception covers no other file.

## Consequences
- Easier:
  - claims hold up when someone asks how they were measured;
  - every point carries its parameters and file;
  - the comparison stays fair even though our graph keeps a pinned spanning tree in its neighbour lists (ADR 0012), because that cost shows up in recall rather than hiding behind `ef`;
  - any other analysis can be rerun from the kept raw points.
- Harder:
  - a full sweep is 9 build configurations × 11 `ef` values × 3 libraries (plus the second hnswlib build);
  - frontier and interpolation code needs its own tests (a hand-made frontier with known answers);
  - macOS numbers stay softer than Linux ones until M12;
  - the harness must work without anyone on the machine from day one (headless, metadata-aware, drift-checked), which is more up-front work in M3 than a local-only script.
- Revisit if:
  - frontiers are too sparse near 0.95 for interpolation to be trusted (then add `ef` values near the crossing);
  - the project's main use case becomes multithreaded serving;
  - ann-benchmarks becomes the expected reference for the audience (then add an export);
  - drift checks fail often on EC2 (then move to a dedicated host or a `.metal` size, and record the change).

## Interview angle
- **Q: Why not compare at the same `ef`?**
  A: `ef` controls effort, not outcome. Two graphs at the same `ef` can differ in recall by several points, so comparing QPS at equal `ef` rewards whichever graph is worse at turning effort into recall. Users choose a recall target, so we compare QPS at the same recall, read off each library's best trade-off curve.
- **Q: Why is the headline single-threaded when servers use every core?**
  A: Single-thread QPS isolates what the index does per query: distance computations, cache behaviour, the graph's quality. Multithreaded throughput mostly measures memory bandwidth and the thread runtime. We report multithreaded numbers too, labelled, but the claim about the code rests on the single-thread number.
- **Q: How do you trust benchmark numbers from a shared cloud host?**
  A: Every comparison is made inside one session on one instance, pinned with `taskset`, with the SMT sibling left idle on x86. A reference point is rerun at the start and end of the session, and if it drifts by more than 10% the session is flagged and rerun. The instance type, AMI, governor and turbo state are read from the machine and recorded, so a result can be traced to exactly where it ran.
- **Q: How do you keep interpolation from flattering you?**
  A: Interpolation runs only between two measured frontier points that bracket the target, never beyond them, and the conservative measured value is reported next to it. If a library never reaches 0.95, it says "not reached" rather than a guess. Every input point stays in the results file, so anyone can redo the calculation.
