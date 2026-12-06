.PHONY: setup build dev data fmt lint test test-fast py bench perf bench-up bench-down

setup:
	rustup component add rustfmt clippy
	cd bench && uv sync

build:
	cargo build --release

# Quick local loop: build + sweep on the 10K subset (works once M1/M2 are in).
dev:
	cargo run --release --bin vindex-bench -- --dataset siftsmall

data:
	./scripts/fetch_data.sh

fmt:
	cargo fmt --all
	cd bench && uv run ruff format .

lint:
	cargo fmt --all -- --check
	cargo clippy --all-targets -- -D warnings
	cd bench && uv run ruff check .

test:
	cargo test --all-targets

test-fast:
	cargo test --lib -q

py:
	cd python && uv run maturin develop --release

bench:
	cd bench && uv run python run.py --dataset $(DATASET)

# Deterministic instruction-count gate (added in M5).
perf:
	cargo bench --bench iai

bench-up:
	cd infra && npx cdk deploy BenchStack

bench-down:
	cd infra && npx cdk destroy BenchStack
