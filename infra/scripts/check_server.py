"""Checks the deployed server, on its machine, as root (ADR 0017). Standard library only.

    check_server.py write <siftsmall directory>   everything up to the reboot
    check_server.py after-reboot <siftsmall directory>

Prints one JSON line per check and stops at the first that fails. Embedded in an SSM document, which
treats double braces as its own parameters: never write them here.
"""

import http.client
import json
import struct
import subprocess
import sys
import threading
import time
from pathlib import Path


def run(*command):
    done = subprocess.run(command, capture_output=True, text=True, check=False)
    if done.returncode != 0:
        raise RuntimeError(f"{command[0]} failed: {done.stderr.strip()[-500:]}")
    return done.stdout


BOOT_ID = Path("boot_id")  # in the directory this runs in


class Machine:
    """The server as infra/scripts/setup-server.sh installs it."""

    def __init__(self):
        lines = Path("/etc/vindex/env").read_text().splitlines()
        self.settings = dict(line.split("=", 1) for line in lines)
        self.image = Path("/etc/vindex/image").read_text().strip()
        self.token = self.settings["VINDEX_WRITE_TOKEN"]

    def port(self):
        return 8080

    def boot_id(self):
        """Different after each start of the machine."""
        return Path("/proc/sys/kernel/random/boot_id").read_text().strip()

    def kill(self):
        run("docker", "kill", "vindex")  # systemd starts it again

    def in_image(self, program, *arguments):
        run("docker", "run", "--rm", "--network", "host", "--env-file", "/etc/vindex/env",
            "-v", "/data:/data", "--entrypoint", program, self.image, *arguments)  # fmt: skip

    def fetch_copy(self, collection, file):
        """Downloads a snapshot from S3 and returns where it is."""
        self.in_image("aws", "s3", "cp", "--only-show-errors",
                      f"{self.settings['VINDEX_S3_URL']}/{collection}/{file}", f"/data/{file}")  # fmt: skip
        return Path("/data") / file  # `restore` wants the name as it was

    def restore(self, copy, name):
        run("systemctl", "stop", "vindex-server")
        try:
            self.in_image("vindex-server", "restore", str(copy), name)
        finally:
            run("systemctl", "start", "vindex-server")


def call(machine, method, path, body=None):
    connection = http.client.HTTPConnection("127.0.0.1", machine.port(), timeout=120)
    try:
        data = None if body is None else json.dumps(body)
        connection.request(method, path, data, {"Authorization": f"Bearer {machine.token}"})
        answer = connection.getresponse()
        text = answer.read().decode()
    finally:
        connection.close()
    if answer.status not in (200, 201):
        raise RuntimeError(f"{method} {path}: {answer.status} {text[:300]}")
    return json.loads(text)


def wait_until_up(machine, seconds=300):
    end = time.monotonic() + seconds
    while True:
        try:
            return call(machine, "GET", "/health")
        except (OSError, http.client.HTTPException, RuntimeError):
            if time.monotonic() > end:
                raise
            time.sleep(0.2)


def read_vecs(path, kind):
    data = path.read_bytes()
    (dims,) = struct.unpack_from("<i", data)
    row = 4 * (dims + 1)
    return [list(struct.unpack_from(f"<{dims}{kind}", data, at + 4))
            for at in range(0, len(data), row)]  # fmt: skip


def search_all(machine, collection, queries):
    path = f"/collections/{collection}/search"
    return [[r["id"] for r in call(machine, "POST", path, {"vector": q, "k": 10, "ef": 64})["results"]]
            for q in queries]  # fmt: skip


def recall(found, truth):
    return sum(len(set(f) & set(t[:10])) for f, t in zip(found, truth)) / (10 * len(found))


def check(name, good, **details):
    print(json.dumps(dict(check=name, passed=bool(good), **details)), flush=True)
    if not good:
        raise SystemExit(1)


def size(machine, collection):
    return call(machine, "GET", f"/collections/{collection}/stats")["size"]


def kill_while_writing(machine, first_id, dims, seconds):
    """One client writes one point at a time, and is always sure of every point but the last."""
    acknowledged, stop = [], threading.Event()

    def write():
        point = first_id
        while not stop.is_set():
            points = [{"id": point, "vector": [float(point % 1000)] * dims}]
            try:
                call(machine, "POST", "/collections/killed/points", {"points": points})
            except (OSError, http.client.HTTPException):
                return
            acknowledged.append(point)
            point += 1

    writer = threading.Thread(target=write)
    writer.start()
    time.sleep(seconds)
    machine.kill()
    stop.set()
    writer.join()
    return len(acknowledged)


def check_writes(machine, data):
    base = read_vecs(data / "siftsmall_base.fvecs", "f")
    queries = read_vecs(data / "siftsmall_query.fvecs", "f")
    truth = read_vecs(data / "siftsmall_groundtruth.ivecs", "i")
    wait_until_up(machine)
    BOOT_ID.write_text(machine.boot_id())
    shape = {"dims": len(base[0]), "capacity": 20000}
    call(machine, "PUT", "/collections/docs", shape)
    for at in range(0, len(base), 500):
        points = [{"id": at + i, "vector": v} for i, v in enumerate(base[at : at + 500])]
        call(machine, "POST", "/collections/docs/points", {"points": points})
    before = search_all(machine, "docs", queries)
    found = recall(before, truth)
    check("write and search", size(machine, "docs") == len(base) and found > 0.98,
          points=len(base), recall_at_10=found)  # fmt: skip

    call(machine, "PUT", "/collections/killed", {"dims": 4, "capacity": 100000})
    total = 0
    for kills in range(1, 6):
        expected = size(machine, "killed")
        count = kill_while_writing(machine, kills * 1000000, 4, 1.0)
        wait_until_up(machine)
        stored = size(machine, "killed") - expected
        total += count
        # The one write without an answer may be stored or not.
        if count == 0 or stored not in (count, count + 1):
            check("kill during writes", False, kills=kills, acknowledged=count, stored=stored)
    check("kill during writes", True, kills=5, acknowledged=total, lost=0)

    lsn = call(machine, "POST", "/collections/docs/snapshot")["lsn"]
    file, end, copy = f"snapshot-{lsn:020d}.vidx", time.monotonic() + 60, None
    while copy is None:
        try:
            copy = machine.fetch_copy("docs", file)
        except RuntimeError:
            if time.monotonic() > end:
                raise
            time.sleep(1)
    check("snapshot arrives in S3", True, file=file, bytes=copy.stat().st_size)
    machine.restore(copy, "restored")
    copy.unlink()
    wait_until_up(machine)
    same = search_all(machine, "restored", queries) == before
    check("restore from S3", same and size(machine, "restored") == len(base))


def check_after_reboot(machine, data):
    if machine.boot_id() == BOOT_ID.read_text():
        check("reboot", False, reason="the machine has not restarted")
    queries = read_vecs(data / "siftsmall_query.fvecs", "f")
    truth = read_vecs(data / "siftsmall_groundtruth.ivecs", "i")
    wait_until_up(machine)
    found = recall(search_all(machine, "docs", queries), truth)
    check("reboot", size(machine, "docs") == 10000 and found > 0.98, recall_at_10=found)


if __name__ == "__main__":
    steps = {"write": check_writes, "after-reboot": check_after_reboot}
    steps[sys.argv[1]](Machine(), Path(sys.argv[2]))
