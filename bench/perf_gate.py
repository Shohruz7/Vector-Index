"""Deterministic performance gate (M5, SPEC §8.3): callgrind instruction counts of insert and
search, this tree against a base commit. Linux only (Valgrind). Standard library only.

    make perf                                   # base = merge base with origin/main
    python3 bench/perf_gate.py --base <commit>

Both sides are built here with the same compiler, so no baseline file can go stale. Exits 1 if a
count rises by more than 5%, can't be measured, or comes from the scalar kernels. If the base commit has no driver (the commit
that adds the gate), it prints the counts and says that nothing was compared.
"""

from __future__ import annotations

import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
LIMIT = 0.05
DRIVER = "tools/perf_driver.cpp"
COUNTED = {"insert": "vindex::Index::add_batch*", "search": "vindex::Index::search*"}


class GateError(RuntimeError):
    """The counts can't be trusted or compared."""


def parse_run(stdout: str, stderr: str, what: str) -> tuple[str, int]:
    """(kernel, instructions) from one callgrind run of the driver."""
    kernel = re.search(r"^kernel=(\w+)$", stdout, re.MULTILINE)
    count = re.search(r"Collected : (\d+)", stderr)
    if kernel and kernel[1] == "scalar":
        raise GateError(f"{what}: ran the scalar kernels, so SIMD regressions would go unseen")
    if not kernel or not count or int(count[1]) == 0:
        raise GateError(f"{what}: no instruction count or kernel in the output:\n{stderr[-800:]}")
    return kernel[1], int(count[1])


def compare(base: dict[str, tuple[str, int]], head: dict[str, tuple[str, int]]) -> list[str]:
    """Problems found (empty = pass)."""
    problems = []
    for what, (kernel, count) in head.items():
        base_kernel, base_count = base[what]
        change = count / base_count - 1
        print(f"{what}: {base_count:,} -> {count:,} instructions ({change:+.2%})")
        if kernel != base_kernel:
            problems.append(f"{what}: kernel changed from {base_kernel} to {kernel}")
        if count > base_count * (1 + LIMIT):
            problems.append(f"{what}: {change:+.2%} instructions, limit +{LIMIT:.0%}")
    return problems


def build(source: Path, out: Path) -> Path:
    subprocess.run(["cmake", "-S", source, "-B", out, "-G", "Ninja",
                    "-DCMAKE_BUILD_TYPE=RelWithDebInfo", "-DVINDEX_BUILD_TESTS=OFF",
                    "-DCMAKE_CXX_FLAGS_RELWITHDEBINFO=-O3 -g -DNDEBUG"], check=True, stdout=subprocess.DEVNULL)  # fmt: skip
    subprocess.run(["cmake", "--build", out, "--target", "vindex-perf-driver"],
                   check=True, stdout=subprocess.DEVNULL)  # fmt: skip
    return out / "vindex-perf-driver"


def measure(driver: Path, data: Path) -> dict[str, tuple[str, int]]:
    env = {k: v for k, v in os.environ.items() if k != "VINDEX_FORCE_SCALAR"}

    def one(item: tuple[str, str]) -> tuple[str, tuple[str, int]]:
        what, function = item
        done = subprocess.run(
            ["valgrind", "--tool=callgrind", "--callgrind-out-file=/dev/null",
             f"--toggle-collect={function}", driver, data],
            capture_output=True, text=True, check=False, env=env,
        )  # fmt: skip
        if done.returncode != 0:
            raise GateError(f"{what}: exit {done.returncode}\n{done.stderr[-800:]}")
        return what, parse_run(done.stdout, done.stderr, what)

    with ThreadPoolExecutor(len(COUNTED)) as pool:
        return dict(pool.map(one, COUNTED.items()))


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawTextHelpFormatter)
    p.add_argument("--base", required=True, help="commit to compare with")
    p.add_argument("--data", type=Path, default=REPO / "data/siftsmall")
    a = p.parse_args()
    try:
        with tempfile.TemporaryDirectory() as tmp:
            head = measure(build(REPO, Path(tmp) / "head"), a.data)
            print("kernel:", head["search"][0])
            tree = Path(tmp) / "base-src"
            tree.mkdir()
            archive = subprocess.run(
                ["git", "-C", REPO, "archive", a.base], check=True, capture_output=True
            ).stdout
            subprocess.run(["tar", "-x", "-C", tree], input=archive, check=True)
            if not (tree / DRIVER).exists():
                for what, (_, count) in head.items():
                    print(f"{what}: {count:,} instructions")
                print(f"NOT COMPARED: {a.base} has no {DRIVER} to measure")
                return 0
            # Same workload on both sides, even if this branch changes the driver.
            shutil.copy(REPO / DRIVER, tree / DRIVER)
            problems = compare(measure(build(tree, Path(tmp) / "base"), a.data), head)
    except (GateError, subprocess.CalledProcessError, OSError) as e:
        print(f"perf gate: {e}", file=sys.stderr)
        return 1
    for problem in problems:
        print(f"FAIL {problem}", file=sys.stderr)
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
