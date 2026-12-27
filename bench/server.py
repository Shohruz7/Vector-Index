"""The HTTP server's speed (SPEC §12.6, ADR 0017): writes, searches with 64 clients, recovery.

    uv run python server.py --dataset sift1m

Starts vindex-server on this machine and writes server-<dataset>-<date>-<sha>.json:
- writes: points per second into an empty collection, durable with several group waits, and fast;
- load: the whole dataset, durable, 100 points per request;
- searches: QPS, latency and recall over HTTP with 1 and 64 clients, beside the time in the index;
- recovery: kill -9, then the time from the start of the process to the first answer.
Clients and server share the machine, so there is no network in these numbers. On Linux the clients
get their own CPUs. "ceiling" is what the same clients reach on GET /health: a search rate close
to it measures the clients, not the server.
A vindex-bench reference point before and after is the drift check.
Exit codes: 0 ok, 1 a step failed, 2 bad arguments, 3 drift flagged (the file is still written).
"""

from __future__ import annotations

import argparse
import http.client
import json
import multiprocessing
import os
import secrets
import selectors
import signal
import socket
import statistics
import subprocess
import sys
import tempfile
import time
from collections.abc import Iterator
from contextlib import contextmanager
from pathlib import Path

import numpy as np
from prometheus_client.parser import text_string_to_metric_families

import datasets
import envinfo
import schema
import sweep
import timing

BENCH = Path(__file__).resolve().parent
K = 10
CLIENTS = 64
CLIENT_PROCESSES = 2
LOAD_BATCH = 100
DRIFT_THRESHOLD = 0.10  # ADR 0010
NO_SNAPSHOTS = str(2**62)
SNAPSHOT_POINTS = 100_000  # the server's default, for the load
# (durability, group wait in ms, points per request)
WRITES = [
    ("durable", 0, 1), ("durable", 1, 1), ("durable", 2, 1), ("durable", 5, 1), ("fast", 0, 1),
    ("durable", 0, LOAD_BATCH), ("fast", 0, LOAD_BATCH),
]  # fmt: skip
SIZES = {
    "siftsmall": {"write_points": 2_000, "seconds": 0.3, "wal": (0, 1_000, 2_000)},
    "sift1m": {"write_points": 20_000, "seconds": 5.0, "wal": (0, 10_000, 50_000, 100_000)},
}
EF = {1: (64,), CLIENTS: (16, 32, 64, 128, 256)}
EF_FEWER = {CLIENTS: (64, 128, 256)}  # with fewer searches at once than cores


# ---- clients ----


def request(method: str, target: str, token: str, body: bytes = b"") -> bytes:
    head = (
        f"{method} {target} HTTP/1.1\r\nHost: localhost\r\nAuthorization: Bearer {token}\r\n"
        f"Content-Type: application/json\r\nContent-Length: {len(body)}\r\n\r\n"
    )
    return head.encode() + body


class Connection:
    """One client: sends a request, waits for its answer, sends the next."""

    def __init__(self, port: int) -> None:
        self.port = port
        self.open()

    def open(self) -> None:
        self.socket = socket.create_connection(("127.0.0.1", self.port), timeout=60)
        self.socket.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)

    def send(self, index: int, data: bytes) -> None:
        self.index, self.received, self.start = index, b"", time.perf_counter()
        self.socket.sendall(data)

    def receive(self) -> bytes | None:
        """The body, once it is complete. Raises unless the status is 200."""
        chunk = self.socket.recv(1 << 16)
        if not chunk:
            raise RuntimeError("the server closed a connection before it answered")
        self.received += chunk
        head, separator, body = self.received.partition(b"\r\n\r\n")
        if not separator:
            return None
        head = head.lower()
        length = int(head.split(b"content-length:", 1)[1].split(b"\r\n", 1)[0])
        if len(body) < length:
            return None
        if not head.startswith(b"http/1.1 200"):
            raise RuntimeError(f"the server answered {self.received[:500]!r}")
        return body


def client_process(part, port, connections, requests, seconds, keep, cpus, barrier, results):
    """Sends its requests once, or over and over for `seconds`. Reports (start, end, latencies,
    bodies by request, CPU seconds), or an error text."""
    try:
        if cpus:
            os.sched_setaffinity(0, cpus)
        clients = [Connection(port) for _ in range(min(connections, len(requests)))]
        selector = selectors.DefaultSelector()
        latencies, bodies, sent = [], {}, 0
        barrier.wait(60)
        cpu, start = time.process_time(), time.perf_counter()

        def send_next(c: Connection) -> bool:
            nonlocal sent
            done = time.perf_counter() - start >= seconds if seconds else sent == len(requests)
            if done:
                return False
            c.send(sent % len(requests), requests[sent % len(requests)])
            sent += 1
            return True

        for c in clients:
            if send_next(c):
                selector.register(c.socket, selectors.EVENT_READ, c)
        while selector.get_map():
            for key, _ in selector.select():
                c = key.data
                body = c.receive()
                if body is None:
                    continue
                latencies.append(time.perf_counter() - c.start)
                if keep:
                    bodies[c.index] = body
                # The server closes a connection after a number of requests. The next request's
                # time then includes no reconnect, but the rate does.
                if b"connection: close" in c.received[:500].lower():
                    selector.unregister(c.socket)
                    c.socket.close()
                    c.open()
                    selector.register(c.socket, selectors.EVENT_READ, c)
                if not send_next(c):
                    selector.unregister(c.socket)
                    c.socket.close()
        end = time.perf_counter()
        results.put((start, end, latencies, bodies, time.process_time() - cpu, part))
    except Exception as e:  # noqa: BLE001 (the parent reports it)
        barrier.abort()
        results.put(f"{type(e).__name__}: {e}")


def drive(port: int, requests: list[bytes], clients: int, *, seconds: float = 0,
          keep: bool = False, cpus: list[int] | None = None) -> dict:  # fmt: skip
    """Runs the clients. Times come from perf_counter, which all processes of a machine share."""
    n = min(CLIENT_PROCESSES, clients, len(requests))
    context = multiprocessing.get_context("fork")  # hands over the requests without a copy
    barrier, results = context.Barrier(n), context.SimpleQueue()
    processes = [
        context.Process(target=client_process, daemon=True, args=(
            i, port, clients // n + (i < clients % n), requests[i::n], seconds, keep,
            cpus, barrier, results))
        for i in range(n)
    ]  # fmt: skip
    for p in processes:
        p.start()
    parts = [results.get() for _ in processes]
    for p in processes:
        p.join()
    errors = [p for p in parts if isinstance(p, str)]
    if errors:  # a broken barrier in one process is the echo of the other's error
        raise RuntimeError(next((e for e in errors if "BrokenBarrier" not in e), errors[0]))
    elapsed = max(p[1] for p in parts) - min(p[0] for p in parts)
    latencies = sorted(x for p in parts for x in p[2])
    out = {
        "requests": len(latencies),
        "seconds": elapsed,
        "rate": len(latencies) / elapsed,
        "latency_us": {f"p{q}": timing.percentile(latencies, q) * 1e6 for q in (50, 99)},
        "client_cpu": sum(p[4] for p in parts) / elapsed / n,  # 1.0: the clients were the limit
    }
    if keep:
        # Process i got requests i, i + n, i + 2n, ...
        bodies = {p[5] + n * at: body for p in parts for at, body in p[3].items()}
        out["bodies"] = [bodies[i] for i in range(len(requests))]
    return out


# ---- server ----


class Server:
    def __init__(self, binary: Path, data: Path, cpus: list[int], **settings: str) -> None:
        self.token = secrets.token_hex(16)
        self.log = data.with_suffix(".log")
        data.mkdir(exist_ok=True)
        environment = {k: v for k, v in envinfo.default_kernel_env().items()
                       if not k.startswith("VINDEX_")}  # fmt: skip
        environment |= {
            "VINDEX_DATA": str(data), "VINDEX_LISTEN": "127.0.0.1:0",
            "VINDEX_READ_TOKEN": secrets.token_hex(16), "VINDEX_WRITE_TOKEN": self.token,
            "VINDEX_SEARCHES": str(len(cpus) or os.cpu_count()), **settings,
        }  # fmt: skip
        pin = ["taskset", "-c", ",".join(map(str, cpus))] if cpus else []
        start = time.perf_counter()
        with self.log.open("w") as log:
            self.process = subprocess.Popen([*pin, str(binary)], env=environment, stderr=log)
        try:
            self.port = self._wait_for_port()
            self.call("GET", "/health")
        except BaseException:
            self.process.kill()
            self.process.wait()
            raise
        self.start_seconds = time.perf_counter() - start

    def _wait_for_port(self) -> int:
        while True:
            for line in self.log.read_text().splitlines(keepends=True):
                if "listening on" in line and line.endswith("\n"):
                    return int(json.loads(line)["message"].rsplit(":", 1)[1])
            if self.process.poll() is not None:
                raise RuntimeError(f"vindex-server ended: {self.log.read_text()[-500:]}")
            time.sleep(0.001)

    def call(self, method: str, target: str, body: object = None) -> bytes:
        connection = http.client.HTTPConnection("127.0.0.1", self.port, timeout=3600)
        try:
            data = b"" if body is None else json.dumps(body).encode()
            connection.request(method, target, data, {"Authorization": f"Bearer {self.token}"})
            answer = connection.getresponse()
            text = answer.read()
        finally:
            connection.close()
        if answer.status not in (200, 201):
            raise RuntimeError(f"{method} {target}: {answer.status} {text[:500]!r}")
        return text

    def create(self, dims: int, capacity: int) -> None:
        self.call("PUT", "/collections/bench", {"dims": dims, "capacity": capacity, "m": 16,
                                                "ef_construction": 200})  # fmt: skip

    def stats(self) -> dict:
        return json.loads(self.call("GET", "/collections/bench/stats"))

    def metric(self, sample: str) -> float:
        families = text_string_to_metric_families(self.call("GET", "/metrics").decode())
        return sum(s.value for f in families for s in f.samples if s.name == sample)

    def stop(self, number: int = signal.SIGTERM) -> None:
        self.process.send_signal(number)
        code = self.process.wait()
        if number == signal.SIGTERM and code != 0:
            raise RuntimeError(f"vindex-server exited with {code}: {self.log.read_text()[-500:]}")


@contextmanager
def serving(*args, **settings: str) -> Iterator[Server]:
    server = Server(*args, **settings)
    try:
        yield server
        if server.process.poll() is None:
            server.stop()
    finally:
        if server.process.poll() is None:
            server.process.kill()
            server.process.wait()


def upserts(server: Server, vectors: np.ndarray, first_id: int, batch: int) -> list[bytes]:
    out = []
    for at in range(0, len(vectors), batch):
        points = [{"id": first_id + at + i, "vector": v}
                  for i, v in enumerate(vectors[at : at + batch].tolist())]  # fmt: skip
        body = json.dumps({"points": points}, separators=(",", ":")).encode()
        out.append(request("POST", "/collections/bench/points", server.token, body))
    return out


# ---- measurements ----


def split_cpus() -> tuple[list[int], list[int]]:
    """(server, clients): on Linux the clients get two CPUs, one whole core where there is SMT."""
    if not sys.platform.startswith("linux"):
        return [], []
    cpus = sorted(os.sched_getaffinity(0))
    if len(cpus) < 4:
        return [], []
    siblings = envinfo.thread_siblings(cpus[-1]) or []
    clients = siblings if len(siblings) == 2 and set(siblings) <= set(cpus) else cpus[-2:]
    return [c for c in cpus if c not in clients], sorted(clients)


def measure_write(start, ds, durability: str, wait_ms: int, batch: int, points: int,
                  clients: list[int]) -> dict:  # fmt: skip
    with start(VINDEX_DURABILITY=durability, VINDEX_GROUP_WAIT_MS=str(wait_ms),
               VINDEX_SNAPSHOT_POINTS=NO_SNAPSHOTS) as server:  # fmt: skip
        server.create(ds.base.shape[1], points)
        run = drive(server.port, upserts(server, ds.base[:points], 0, batch), CLIENTS, cpus=clients)
        stats = server.stats()
    if stats["size"] != points:
        raise RuntimeError(f"{stats['size']} points after {points} upserts")
    return run | {"points_per_second": points / run["seconds"], "syncs": stats["syncs"]}


def summarise_writes(samples: list[list[dict]]) -> list[dict]:
    """`samples[round][configuration]`, so that a slow spell doesn't hit one configuration only."""
    out = []
    for (durability, wait_ms, batch), runs in zip(WRITES, zip(*samples, strict=True), strict=True):
        rates = [r["points_per_second"] for r in runs]
        median = statistics.median(rates)
        out.append({
            "durability": durability, "group_wait_ms": wait_ms, "points_per_request": batch,
            "clients": CLIENTS,
            "points_per_second": {"median": median, "samples": rates,
                                  "spread": (max(rates) - min(rates)) / median},
            "latency_us": {q: statistics.median(r["latency_us"][q] for r in runs)
                           for q in ("p50", "p99")},
            "requests_per_sync": statistics.median(
                r["requests"] / max(1, r["syncs"]) for r in runs),
        })  # fmt: skip
    return out


def search_limits(cores: int) -> list[int]:
    """Searches at once: the default, one per core, and one and two fewer. With all cores searching,
    the threads that read requests may wait long for one."""
    return [n for n in (cores, cores - 1, cores - 2) if n >= 1]


def measure_searches(server: Server, ds, seconds: float, samples: int, cpus: list[int],
                     at_once: int, points: dict[int, tuple[int, ...]]) -> list[dict]:  # fmt: skip
    out = []
    for clients, efs in points.items():
        for ef in efs:
            requests = [
                request("POST", "/collections/bench/search", server.token,
                        json.dumps({"vector": q, "k": K, "ef": ef}, separators=(",", ":")).encode())
                for q in ds.queries.tolist()
            ]  # fmt: skip
            # Every query once: the warm-up, and the answers for the recall.
            first = drive(server.port, requests, CLIENTS, keep=True, cpus=cpus)
            ids = np.full((len(requests), K), -1, dtype=np.int64)
            for row, body in enumerate(first["bodies"]):
                found = [r["id"] for r in json.loads(body)["results"]]
                ids[row, : len(found)] = found
            before = [server.metric(f"vindex_search_seconds_{s}") for s in ("sum", "count")]
            runs = [drive(server.port, requests, clients, seconds=seconds, cpus=cpus)
                    for _ in range(samples)]  # fmt: skip
            after = [server.metric(f"vindex_search_seconds_{s}") for s in ("sum", "count")]
            rates = [r["rate"] for r in runs]
            median = statistics.median(rates)
            out.append({
                "clients": clients, "ef": ef, "k": K, "searches_at_once": at_once,
                "recall_at_k": datasets.recall_at_k(ids, ds.groundtruth, K),
                "qps": {"median": median, "samples": rates,
                        "spread": (max(rates) - min(rates)) / median},
                "latency_us": {q: statistics.median(r["latency_us"][q] for r in runs)
                               for q in ("p50", "p99")},
                "index_us_mean": (after[0] - before[0]) / (after[1] - before[1]) * 1e6,
                "client_cpu": max(r["client_cpu"] for r in runs),
            })  # fmt: skip
    return out


def measure(a: argparse.Namespace, server_binary: Path, bench_binary: Path, work: Path) -> dict:
    size = SIZES[a.dataset]
    env = envinfo.collect_env(packages=("numpy", "prometheus-client"))
    server_cpus, client_cpus = split_cpus()
    pinning = f"server:{server_cpus} clients:{client_cpus}" if server_cpus else "none"
    host = envinfo.host_info(pinning, cpu=server_cpus[0] if server_cpus else 0)
    ds = datasets.load(a.dataset, a.data_dir)
    n, dims = ds.base.shape
    number = 0

    def reference(phase: str) -> dict[str, float]:
        out = work / f"drift-{phase}.json"  # vindex-bench never overwrites a file
        pin = ["taskset", "-c", str(server_cpus[0])] if server_cpus else []
        cmd = [*pin, str(bench_binary), "--dataset", "siftsmall", "--data-dir", str(a.data_dir),
               "--algorithm", "hnsw", "--m", "16", "--ef-construction", "200", "--seed", "100",
               "--k", str(K), "--runs", "3", "--warmup", "1", "--ef-search", "64",
               "--min-sample-seconds", "1.0" if a.dataset == "sift1m" else "0.05",
               "--out", str(out)]  # fmt: skip
        subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL, env=envinfo.default_kernel_env())
        return {"vindex": json.loads(out.read_text())["points"][0]["qps"]["median"]}

    def start(**settings: str):
        nonlocal number
        number += 1
        return serving(server_binary, work / f"data{number}", server_cpus, **settings)

    print("  run  drift reference", flush=True)
    drift_start = reference("start")
    rounds = []
    for i in range(a.samples):
        print(f"  run  writes, round {i + 1} of {a.samples}", flush=True)
        rounds.append([measure_write(start, ds, *w, size["write_points"], client_cpus)
                       for w in WRITES])  # fmt: skip
    writes = summarise_writes(rounds)

    print("  run  load", flush=True)
    data = work / "loaded"
    capacity = n + sum(size["wal"])
    with serving(server_binary, data, server_cpus,
                 VINDEX_SNAPSHOT_POINTS=str(SNAPSHOT_POINTS)) as server:  # fmt: skip
        server.create(dims, capacity)
        run = drive(server.port, upserts(server, ds.base, 0, LOAD_BATCH), CLIENTS, cpus=client_cpus)
        load = {"durability": "durable", "points": n, "points_per_request": LOAD_BATCH,
                "clients": CLIENTS, "snapshot_points": SNAPSHOT_POINTS, "seconds": run["seconds"],
                "points_per_second": n / run["seconds"], "latency_us": run["latency_us"]}  # fmt: skip
        health = [request("GET", "/health", server.token)] * 1000
        ceiling = {str(c): drive(server.port, health, c, seconds=size["seconds"],
                                 cpus=client_cpus)["rate"] for c in EF}  # fmt: skip
        server.call("POST", "/collections/bench/snapshot")

    searches = []
    for i, at_once in enumerate(search_limits(len(server_cpus) or os.cpu_count())):
        print(f"  run  searches, {at_once} at once", flush=True)
        with serving(server_binary, data, server_cpus, VINDEX_SEARCHES=str(at_once),
                     VINDEX_SNAPSHOT_POINTS=NO_SNAPSHOTS) as server:  # fmt: skip
            searches += measure_searches(server, ds, size["seconds"], a.samples, client_cpus,
                                         at_once, EF if i == 0 else EF_FEWER)  # fmt: skip

    recovery, stored = [], n
    for wal in size["wal"]:
        print(f"  run  recovery, {wal} points in the log", flush=True)
        with serving(server_binary, data, server_cpus,
                     VINDEX_SNAPSHOT_POINTS=NO_SNAPSHOTS) as server:  # fmt: skip
            if wal:
                server.call("POST", "/collections/bench/snapshot")
                drive(server.port, upserts(server, ds.base[:wal], stored, LOAD_BATCH), CLIENTS,
                      cpus=client_cpus)  # fmt: skip
                stored += wal
            server.stop(signal.SIGKILL)
        starts = []
        for _ in range(a.samples):
            with serving(server_binary, data, server_cpus,
                         VINDEX_SNAPSHOT_POINTS=NO_SNAPSHOTS) as server:  # fmt: skip
                starts.append(server.start_seconds)
                stats = server.stats()
                server.stop(signal.SIGKILL)
            if stats["size"] != stored or stats["last_lsn"] - stats["snapshot_lsn"] != (
                wal // LOAD_BATCH
            ):
                raise RuntimeError(f"recovered {stats}, expected {stored} points, {wal} logged")
        recovery.append({"wal_points": wal, "points": stored,
                         "seconds": {"median": statistics.median(starts), "samples": starts}})  # fmt: skip

    return {
        "schema_version": 2,
        "kind": "server",
        "name": f"server-{a.dataset}",
        "env": env,
        "host": host,
        "drift": sweep.drift_summary(drift_start, reference("end"), DRIFT_THRESHOLD),
        "dataset": {"name": a.dataset, "n_base": n, "n_queries": len(ds.queries), "dims": dims,
                    "metric": ds.metric},
        "config": {"m": 16, "ef_construction": 200, "k": K, "samples": a.samples,
                   "client_processes": CLIENT_PROCESSES, "write_points": size["write_points"],
                   "min_sample_seconds": size["seconds"]},
        "writes": writes,
        "load": load,
        "ceiling": ceiling,
        "searches": searches,
        "recovery": recovery,
    }  # fmt: skip


def table(doc: dict) -> str:
    rows = [
        f"{'writes':8} {'wait ms':>7} {'batch':>5} {'points/s':>9} {'p99 ms':>7} {'req/sync':>8}"
    ]
    for w in doc["writes"]:
        rows.append(f"{w['durability']:8} {w['group_wait_ms']:7} {w['points_per_request']:5} "
                    f"{w['points_per_second']['median']:9.0f} {w['latency_us']['p99'] / 1e3:7.2f} "
                    f"{w['requests_per_sync']:8.1f}")  # fmt: skip
    rows.append(f"load: {doc['load']['points_per_second']:.0f} points/s")
    rows.append(f"{'clients':>7} {'at once':>7} {'ef':>4} {'recall':>7} {'QPS':>7} {'p50 ms':>7} {'p99 ms':>7} "
                f"{'index us':>8} {'ceiling':>8}")  # fmt: skip
    for s in doc["searches"]:
        rows.append(f"{s['clients']:7} {s['searches_at_once']:7} {s['ef']:4} {s['recall_at_k']:7.4f} "
                    f"{s['qps']['median']:7.0f} {s['latency_us']['p50'] / 1e3:7.2f} "
                    f"{s['latency_us']['p99'] / 1e3:7.2f} {s['index_us_mean']:8.0f} "
                    f"{doc['ceiling'][str(s['clients'])]:8.0f}")  # fmt: skip
    rows += [f"recovery, {r['wal_points']} logged points: {r['seconds']['median']:.3f} s"
             for r in doc["recovery"]]  # fmt: skip
    return "\n".join(rows)


def main(argv: list[str] | None = None) -> int:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawTextHelpFormatter)
    p.add_argument("--dataset", required=True, choices=sorted(SIZES))
    p.add_argument("--data-dir", type=Path, default=envinfo.REPO / "data")
    p.add_argument("--out-dir", type=Path, default=BENCH / "results")
    p.add_argument("--work-root", type=Path, default=BENCH / "work", help="the server's disk")
    p.add_argument("--build-dir", type=Path, help="use these binaries instead of building them")
    p.add_argument("--samples", type=int, default=3)
    a = p.parse_args(argv)
    if a.samples < 1:
        print("server.py: --samples must be >= 1", file=sys.stderr)
        return 2
    try:
        for directory in (a.out_dir, a.work_root):  # fail now, not after the measurements
            directory.mkdir(parents=True, exist_ok=True)
            with tempfile.TemporaryFile(dir=directory):
                pass
        if a.build_dir is None:
            for cmd in (["--preset", "release"], ["--build", "--preset", "release", "--target",
                                                  "vindex-server", "vindex-bench"]):  # fmt: skip
                subprocess.run(["cmake", *cmd], cwd=envinfo.REPO, check=True,
                               stdout=subprocess.DEVNULL)  # fmt: skip
        build = (a.build_dir or envinfo.REPO / "build/release").resolve()
        with tempfile.TemporaryDirectory(prefix="server-", dir=a.work_root) as tmp:
            doc = measure(a, build / "vindex-server", build / "vindex-bench", Path(tmp).resolve())
        schema.validate(doc)
        name = (f"server-{a.dataset}-{envinfo.date_stamp(doc['env'])}-"
                f"{envinfo.short_sha(doc['env'])}.json")  # fmt: skip
        path = envinfo.write_results(doc, a.out_dir / name)
    except (RuntimeError, ValueError, OSError, subprocess.CalledProcessError) as e:
        print(f"server.py: {e}", file=sys.stderr)
        return 1
    print(f"{table(doc)}\nwrote {path}")
    if doc["drift"]["flagged"]:
        print("server.py: drift check FLAGGED: not citable, rerun it", file=sys.stderr)
        return sweep.EXIT_DRIFT
    return 0


if __name__ == "__main__":
    sys.exit(main())
