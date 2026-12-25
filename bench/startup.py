"""How fast a saved index starts (M8): Index.load against open_mmap, cold and warm.

    uv run python startup.py --dataset sift1m

Builds one index, saves it as f32 and int8 (in the work directory, deleted at the end), then opens
each file with load and with mmap in a new process per sample. Writes one file,
startup-<dataset>-<date>-<sha>.json.

A cold sample empties the page cache first with `sudo purge` (macOS only). sudo asks for your
password once, at the start; this script never sees it. --warm-only skips the cold samples.
Exit codes: 0 ok, 1 a step failed, 2 bad arguments.
"""

from __future__ import annotations

import argparse
import json
import statistics
import subprocess
import sys
import tempfile
import threading
from collections.abc import Iterator
from contextlib import contextmanager
from pathlib import Path

import envinfo
import schema

BENCH = Path(__file__).resolve().parent
COMMON = ["--algorithm", "hnsw", "--k", "10", "--ef-search", "64"]
BUILD = ["--m", "16", "--ef-construction", "200", "--seed", "100", "--runs", "1"]
INT8 = ["--rerank-k", "50"]
FILES = {"f32": [], "int8": INT8}


def purge() -> None:
    subprocess.run(["sudo", "-n", "purge"], check=True)


def read_file(path: Path) -> None:
    """Brings the whole file into the page cache."""
    with path.open("rb", buffering=0) as f:
        while f.read(1 << 24):
            pass


@contextmanager
def sudo_session() -> Iterator[None]:
    """Asks for the password now, and keeps sudo from asking again until the block ends."""
    subprocess.run(["sudo", "-v"], check=True)
    done = threading.Event()

    def refresh() -> None:
        while not done.wait(60):
            subprocess.run(["sudo", "-n", "-v"], check=False)

    thread = threading.Thread(target=refresh, daemon=True)
    thread.start()
    try:
        yield
    finally:
        done.set()
        thread.join()


def table(runs: list[dict]) -> str:
    """Medians over the samples of each kind of start. The faults show whether cold was cold."""
    header = (
        f"{'file':5} {'open':5} {'cache':5} {'open s':>9} {'1st result s':>13} "
        f"{'first queries s':>16} {'faults: open':>13} {'queries':>8} {'QPS after':>10}"
    )
    rows = [header]
    groups: dict[tuple[str, str, str], list[dict]] = {}
    for run in runs:
        o = run["open"]
        file = "int8" if "quant" in run["config"] else "f32"
        groups.setdefault((file, o["mode"], o["cache"]), []).append(run)
    for (file, mode, cache), group in sorted(groups.items()):
        opens = [r["open"] for r in group]
        rows.append(
            f"{file:5} {mode:5} {cache:5} "
            f"{statistics.median(o['seconds'] for o in opens):9.4f} "
            f"{statistics.median(o['first_result_seconds'] for o in opens):13.4f} "
            f"{statistics.median(o['first_queries']['seconds'] for o in opens):16.4f} "
            f"{statistics.median(o['pages']['major_faults'] for o in opens):13.0f} "
            f"{statistics.median(o['first_queries']['pages']['major_faults'] for o in opens):8.0f} "
            f"{statistics.median(r['points'][0]['qps']['median'] for r in group):10.0f}"
        )
    return "\n".join(rows)


def main(argv: list[str] | None = None) -> int:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawTextHelpFormatter)
    p.add_argument("--dataset", required=True, choices=("siftsmall", "sift1m"))
    p.add_argument("--data-dir", type=Path, default=envinfo.REPO / "data")
    p.add_argument("--out-dir", type=Path, default=BENCH / "results")
    p.add_argument("--work-root", type=Path, default=BENCH / "work")
    p.add_argument("--vindex-bench", type=Path, help="use this binary instead of building it")
    p.add_argument("--samples", type=int, default=3, help="processes per kind of start")
    p.add_argument("--warm-only", action="store_true", help="no cold samples, no sudo")
    a = p.parse_args(argv)
    if a.samples < 1:
        print("startup.py: --samples must be >= 1", file=sys.stderr)
        return 2
    if not a.warm_only and sys.platform != "darwin":
        print("startup.py: cold samples need macOS; use --warm-only", file=sys.stderr)
        return 2
    try:
        if a.warm_only:
            return measure(a, ("warm",))
        with sudo_session():
            return measure(a, ("cold", "warm"))
    except (RuntimeError, ValueError, OSError, subprocess.CalledProcessError) as e:
        print(f"startup.py: {e}", file=sys.stderr)
        return 1


def measure(a: argparse.Namespace, caches: tuple[str, ...]) -> int:
    for directory in (a.out_dir, a.work_root):  # fail now, not after the measurements
        directory.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryFile(dir=directory):
            pass
    env = envinfo.collect_env(packages=("numpy",))
    if a.vindex_bench is None:
        for cmd in (["--preset", "release"],
                    ["--build", "--preset", "release", "--target", "vindex-bench"]):  # fmt: skip
            subprocess.run(["cmake", *cmd], cwd=envinfo.REPO, check=True, stdout=subprocess.DEVNULL)
    binary = (a.vindex_bench or envinfo.REPO / "build/release/vindex-bench").resolve()
    with tempfile.TemporaryDirectory(prefix="startup-", dir=a.work_root) as tmp:
        work = Path(tmp)

        def run(name: str, *extra: str) -> dict:
            print(f"  run  {name}", flush=True)
            out = work / f"{name}.json"
            cmd = [str(binary), "--dataset", a.dataset, "--data-dir", str(a.data_dir), *COMMON,
                   *extra, "--out", str(out)]  # fmt: skip
            done = subprocess.run(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True,
                                  check=False, env=envinfo.default_kernel_env())  # fmt: skip
            if done.returncode != 0 or not out.exists():
                raise RuntimeError(f"{name} failed (exit {done.returncode}): {done.stderr.strip()}")
            doc = json.loads(out.read_text())
            schema.validate(doc)
            return doc

        build = run("build", *BUILD, "--quant", "int8", *INT8, "--save-index", str(work))
        host = envinfo.host_info(build["env"]["pinning"])
        # The build's points: f32, then int8, as in FILES.
        recall = {file: p["recall_at_k"] for file, p in zip(FILES, build["points"], strict=True)}
        runs = []
        # Every kind of start once per round, so that a slow spell doesn't hit only one of them.
        for i in range(a.samples):
            for cache in caches:
                for file, extra in FILES.items():
                    for mode in ("load", "mmap"):
                        path = work / f"{file}.vidx"
                        purge() if cache == "cold" else read_file(path)
                        doc = run(f"{file}-{mode}-{cache}-{i + 1}", *extra,
                                  "--open-index", str(path), "--open-mode", mode)  # fmt: skip
                        doc["open"]["cache"] = cache
                        [point] = doc["points"]
                        if recall[file] != point["recall_at_k"]:
                            raise ValueError(f"{file} {mode}: recall differs from the build's")
                        runs.append(doc)
    doc = {
        "schema_version": 2,
        "kind": "startup",
        "name": f"startup-{a.dataset}",
        "env": env,
        "host": host,
        "build": build,
        "runs": runs,
    }
    schema.validate(doc)
    name = f"startup-{a.dataset}-{envinfo.date_stamp(env)}-{envinfo.short_sha(env)}.json"
    path = envinfo.write_results(doc, a.out_dir / name)
    for file, saved in build["saved"].items():
        print(f"{file}: {saved['file_bytes']:,} bytes, saved in {saved['seconds']:.2f} s")
    print(f"{table(runs)}\nwrote {path}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
