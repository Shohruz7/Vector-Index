//! Benchmark CLI: load a dataset, build, sweep `ef`, write results JSON.
//! Scaffold only; M1 adds brute force, M3 adds the HNSW sweep.

fn main() {
    println!(
        "vindex-bench {} (scaffold; see docs/tasks/M1.md)",
        vindex::version()
    );
}
