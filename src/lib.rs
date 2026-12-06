//! Vector-Index: HNSW vector search built from scratch.
//!
//! Scaffold only. M1 (`docs/tasks/M1.md`) adds loaders, brute force and recall.

/// Crate version, recorded in every benchmark results file.
pub fn version() -> &'static str {
    env!("CARGO_PKG_VERSION")
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn version_is_set() {
        assert!(!version().is_empty());
    }
}
