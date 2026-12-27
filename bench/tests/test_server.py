"""bench/server.py against a small fake vindex-server: the file it writes, and what it refuses."""

from __future__ import annotations

import json
import sys
from pathlib import Path

import numpy as np
import pytest

import datasets
import schema
import server

# Exact search; its "log" is a JSON file, so that a kill -9 loses nothing. FAKE_BUG breaks one thing.
FAKE_SERVER = """#!{python}
import json, os, sys, threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
file = Path(os.environ["VINDEX_DATA"]) / "points.json"
bug = os.environ.get("FAKE_BUG")
state = json.loads(file.read_text()) if file.exists() else dict(points=[], lsn=0, snapshot=0)
if bug == "loses a point" and state["points"]: state["points"].pop()
lock, searches = threading.Lock(), [0]
class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    served = 0
    def log_message(self, *a): pass
    def answer(self, status, body):
        data = body.encode()
        self.send_response(status)
        self.send_header("Content-Length", str(len(data)))
        self.served += 1
        if self.served == 20:  # like the real one, which closes after 100
            self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(data)
    def handle_any(self):
        body = json.loads(self.rfile.read(int(self.headers.get("Content-Length") or 0)) or "null")
        if self.path != "/health" and self.headers["Authorization"] != "Bearer " + os.environ["VINDEX_WRITE_TOKEN"]:
            return self.answer(401, "{{}}")
        with lock:
            if self.path.endswith("/points"):
                if bug == "refuses writes": return self.answer(507, '{{"code": "storage_failed"}}')
                state["points"] += [[p["id"], p["vector"]] for p in body["points"]]
                state["lsn"] += 1
                file.write_text(json.dumps(state))
                return self.answer(200, "{{}}")
            if self.path.endswith("/snapshot"):
                state["snapshot"] = state["lsn"]
                file.write_text(json.dumps(state))
            if self.path.endswith("/stats"):
                return self.answer(200, json.dumps(dict(size=len(state["points"]), last_lsn=state["lsn"],
                                                        snapshot_lsn=state["snapshot"], syncs=1)))
            if self.path.endswith("/search"):
                searches[0] += 1
                d = sorted((sum((a - b) ** 2 for a, b in zip(v, body["vector"])), i) for i, v in state["points"])
                return self.answer(200, json.dumps(dict(results=[dict(id=i, distance=x) for x, i in d[:body["k"]]])))
            if self.path == "/metrics":
                n = searches[0]
                return self.answer(200, "# TYPE vindex_search_seconds histogram\\n"
                    'vindex_search_seconds_bucket{{collection="bench",le="+Inf"}} %d\\n'
                    'vindex_search_seconds_sum{{collection="bench"}} %f\\n'
                    'vindex_search_seconds_count{{collection="bench"}} %d\\n' % (n, n * 0.002, n))
        self.answer(200, "{{}}")
    do_GET = do_PUT = do_POST = handle_any
http = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
http.daemon_threads = True
import signal
signal.signal(signal.SIGTERM, lambda *a: os._exit(0))
print(json.dumps(dict(message="listening on 127.0.0.1:%d" % http.server_port)), file=sys.stderr, flush=True)
http.serve_forever()
"""
FAKE_BENCH = """#!{python}
import json, os, sys
out = sys.argv[sys.argv.index("--out") + 1]
assert not os.path.exists(out)  # the real one would write to another name
slow = os.environ.get("FAKE_DRIFT") and "end" in out
json.dump(dict(points=[dict(qps=dict(median=50.0 if slow else 100.0))]), open(out, "w"))
"""


@pytest.fixture
def run(tmp_path: Path, monkeypatch):
    for name, text in (("vindex-server", FAKE_SERVER), ("vindex-bench", FAKE_BENCH)):
        (tmp_path / name).write_text(text.format(python=sys.executable))
        (tmp_path / name).chmod(0o755)
    random = np.random.default_rng(1)
    base = random.integers(0, 200, (40, 4)).astype(np.float32)
    queries = random.integers(0, 200, (30, 4)).astype(np.float32)
    distances = ((queries[:, None] - base[None]) ** 2).sum(axis=2)
    truth = np.lexsort((np.broadcast_to(np.arange(40), distances.shape), distances))[:, :10]
    ds = datasets.Dataset("siftsmall", base, queries, truth, "l2")
    monkeypatch.setattr(datasets, "load", lambda *a: ds)
    size = {"write_points": 20, "seconds": 0.05, "wal": (0, 10)}
    monkeypatch.setitem(server.SIZES, "siftsmall", size)
    monkeypatch.setattr(server, "LOAD_BATCH", 5)
    monkeypatch.setattr(server, "WRITES", [("durable", 0, 1), ("fast", 0, 5)])
    monkeypatch.setattr(server, "EF", {1: (64,), 64: (16, 64)})
    monkeypatch.setattr(server, "EF_FEWER", {64: (64,)})
    monkeypatch.setattr(server, "search_limits", lambda cores: [3, 2])

    def main(*extra: str) -> int:
        return server.main([
            "--dataset", "siftsmall", "--build-dir", str(tmp_path), "--samples", "2",
            "--out-dir", str(tmp_path / "out"), "--work-root", str(tmp_path / "work"), *extra,
        ])  # fmt: skip

    return main


def results(tmp_path: Path) -> list[Path]:
    return sorted((tmp_path / "out").glob("*"))


def test_writes_a_valid_file_and_leaves_nothing_else(run, tmp_path, capsys) -> None:
    assert run() == 0, capsys.readouterr().err
    [path] = results(tmp_path)
    doc = json.loads(path.read_text())
    schema.validate(doc)
    assert path.name.startswith("server-siftsmall-")
    # The ids came back over HTTP, each beside its own query: an exact search finds them all.
    assert [s["recall_at_k"] for s in doc["searches"]] == [1.0] * 4
    assert [(s["clients"], s["ef"], s["searches_at_once"]) for s in doc["searches"]] == [
        (1, 64, 3), (64, 16, 3), (64, 64, 3), (64, 64, 2),
    ]  # fmt: skip
    assert doc["searches"][0]["index_us_mean"] == pytest.approx(2000, rel=0.01)
    assert [w["durability"] for w in doc["writes"]] == ["durable", "fast"]
    assert [(r["wal_points"], r["points"]) for r in doc["recovery"]] == [(0, 40), (10, 50)]
    assert set(doc["ceiling"]) == {"1", "64"}
    assert list((tmp_path / "work").iterdir()) == []


@pytest.mark.parametrize(
    ("bug", "message"), [("loses a point", "recovered"), ("refuses writes", "storage_failed")]
)
def test_a_wrong_server_gives_no_results_file(
    run, tmp_path, monkeypatch, capsys, bug, message
) -> None:
    monkeypatch.setenv("FAKE_BUG", bug)
    assert run() == 1
    assert not results(tmp_path) and message in capsys.readouterr().err


def test_drift_is_flagged_and_the_file_is_kept(run, tmp_path, monkeypatch, capsys) -> None:
    monkeypatch.setenv("FAKE_DRIFT", "1")
    assert run() == 3
    [path] = results(tmp_path)
    assert json.loads(path.read_text())["drift"]["max_change"] == 1.0
    assert "FLAGGED" in capsys.readouterr().err


def test_a_server_that_does_not_start_is_reported(run, tmp_path, capsys) -> None:
    (tmp_path / "vindex-server").write_text("#!/bin/sh\necho no disk >&2\nexit 1\n")
    assert run() == 1
    assert "no disk" in capsys.readouterr().err


def test_bad_arguments(run) -> None:
    assert run("--samples", "0") == 2


def test_search_limits_never_reach_zero() -> None:
    assert server.search_limits(6) == [6, 5, 4]
    assert server.search_limits(2) == [2, 1]
    assert server.search_limits(1) == [1]


def test_clients_get_a_whole_core(monkeypatch) -> None:
    monkeypatch.setattr(server.sys, "platform", "linux")
    monkeypatch.setattr(server.os, "sched_getaffinity", lambda _: set(range(8)), raising=False)
    monkeypatch.setattr(server.envinfo, "thread_siblings", lambda cpu: [cpu - 4, cpu])  # c7i
    assert server.split_cpus() == ([0, 1, 2, 4, 5, 6], [3, 7])
    monkeypatch.setattr(server.envinfo, "thread_siblings", lambda cpu: [cpu])  # c7g
    assert server.split_cpus() == ([0, 1, 2, 3, 4, 5], [6, 7])
