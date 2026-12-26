.PHONY: setup build release dev data fmt lint tidy test test-fast test-tsan py test-py bench bench-kernels perf bench-base bench-up bench-down infra-check clean

SOURCES := $(shell find include src server tools tests benchmarks fuzz -name '*.cpp' -o -name '*.hpp' 2>/dev/null)
# Apart from SOURCES: `make tidy` uses build/dev, which doesn't know these; lint uses build/python.
PY_SOURCES := $(shell find python/src -name '*.cpp' -o -name '*.hpp')

# clang-format and clang-tidy are pinned to one LLVM version and run through uv, so the
# Mac and CI format and lint identically (no Homebrew LLVM needed).
LLVM_VERSION := 21.1.6
CLANG_FORMAT := uvx --quiet --from clang-format==$(LLVM_VERSION) clang-format
CLANG_TIDY := uvx --quiet --from clang-tidy==$(LLVM_VERSION) clang-tidy
TIDY_EXTRA :=
ifeq ($(shell uname),Darwin)
  TIDY_EXTRA := --extra-arg=-isysroot --extra-arg=$(shell xcrun --show-sdk-path 2>/dev/null)
endif

setup:
	@for t in cmake ninja uv; do command -v $$t >/dev/null || { echo "missing: $$t (see README: Setup)"; exit 1; }; done
	cmake --preset dev
	cmake --preset release
	cd bench && uv sync

# Debug + ASan/UBSan: the default development build.
build:
	cmake --build --preset dev

# Optimised build used for every benchmark number.
release:
	cmake --preset release >/dev/null
	cmake --build --preset release

# Quick local loop: Release build + sweep on the 10K subset (works once M1/M2 are in).
dev: release
	build/release/vindex-bench --dataset siftsmall

data:
	./scripts/fetch_data.sh

fmt:
	$(CLANG_FORMAT) -i $(SOURCES) $(PY_SOURCES)
	cd bench && uv run ruff format .
	cd python && uv run ruff format . ../examples

lint: tidy py
	$(CLANG_FORMAT) --dry-run -Werror $(SOURCES) $(PY_SOURCES)
	$(CLANG_TIDY) -p build/python --quiet $(TIDY_EXTRA) $(filter %.cpp,$(PY_SOURCES))
	cd bench && uv run ruff format --check .
	cd bench && uv run ruff check .
	cd python && uv run --no-sync ruff format --check . ../examples
	cd python && uv run --no-sync ruff check . ../examples

tidy: build
	$(CLANG_TIDY) -p build/dev --quiet $(TIDY_EXTRA) $(filter %.cpp,$(SOURCES))

# Full suite: sanitizer build, then the Release build (catches optimiser-only bugs), then Python.
test: build release
	ctest --preset dev
	ctest --preset release
	$(MAKE) test-py

# Sanitizer build only. Used by the Claude Stop hook.
test-fast: build
	ctest --preset dev

# ThreadSanitizer. Required for any change touching threads, atomics or locks.
test-tsan:
	cmake --preset tsan >/dev/null
	cmake --build --preset tsan
	ctest --preset tsan

# Two syncs: the first installs the build tools, which the build (no isolation) imports. Reinstall
# every time, because uv doesn't notice changes in ../src.
py:
	cd python && uv sync --no-install-project
	cd python && uv sync --reinstall-package vindex-hnsw

# The siftsmall test compares against build/release/vindex-bench.
test-py: py release
	cd python && uv run --no-sync pytest -q

bench: release
	cd bench && uv run python run.py --dataset $(DATASET)

# Distance kernel micro-benchmarks (Google Benchmark); writes bench/results/. Extra flags: ARGS=...
bench-kernels:
	cd bench && uv run python kernels.py $(ARGS)

# Deterministic instruction-count gate with callgrind (Linux only): this tree against its merge
# base with PERF_BASE.
PERF_BASE := origin/main
perf:
	@command -v valgrind >/dev/null || { echo "make perf needs Valgrind (Linux only)"; exit 1; }
	python3 bench/perf_gate.py --base $$(git merge-base $(PERF_BASE) HEAD)

# Cloud benchmarks (ADR 0014, docs/runbooks/cloud-bench.md). The deploy targets cost money.
# The kept stack (bucket, budget, alerts): once, with the address that gets the alerts.
bench-base:
	@test -n "$(ALERT_EMAIL)" || { echo "usage: make bench-base ALERT_EMAIL=you@example.com"; exit 2; }
	cd infra && npx cdk deploy BenchBaseStack --exclusively --parameters BenchBaseStack:AlertEmail=$(ALERT_EMAIL)

# The two machines. bench/cloud.py normally creates and destroys them itself.
bench-up:
	cd infra && npx cdk deploy BenchStack --exclusively

bench-down:
	cd infra && npx cdk destroy BenchStack --exclusively

# No AWS credentials needed.
infra-check:
	cd infra && npm ci && npm run check

clean:
	rm -rf build
