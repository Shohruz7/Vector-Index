from __future__ import annotations

import sys
import threading
from http.server import BaseHTTPRequestHandler, HTTPServer
from pathlib import Path

import pytest

import envinfo
import qos

META = {
    "instance-type": "c7i.2xlarge",
    "placement/region": "us-east-1",
    "placement/availability-zone": "us-east-1b",
    "ami-id": "ami-0abc",
}


class FakeImds(BaseHTTPRequestHandler):
    def do_PUT(self) -> None:
        assert self.path == "/latest/api/token"
        assert self.headers["X-aws-ec2-metadata-token-ttl-seconds"]
        self._reply(200, "tok")

    def do_GET(self) -> None:
        if self.headers.get("X-aws-ec2-metadata-token") != "tok":
            self._reply(401, "")
            return
        key = self.path.removeprefix("/latest/meta-data/")
        self._reply(200, META[key]) if key in META else self._reply(404, "")

    def _reply(self, code: int, body: str) -> None:
        self.send_response(code)
        self.end_headers()
        self.wfile.write(body.encode())

    def log_message(self, *args) -> None:  # keep pytest output clean
        pass


@pytest.fixture
def imds_url():
    server = HTTPServer(("127.0.0.1", 0), FakeImds)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    yield f"http://127.0.0.1:{server.server_address[1]}"
    server.shutdown()


def test_imdsv2_token_then_metadata(imds_url: str) -> None:
    assert envinfo.cloud_metadata(imds_url) == {
        "provider": "aws",
        "instance_type": "c7i.2xlarge",
        "region": "us-east-1",
        "availability_zone": "us-east-1b",
        "ami_id": "ami-0abc",
    }


def test_imds_unreachable_is_none() -> None:
    # Port 9 on localhost (discard) is closed: connection refused, quickly.
    assert envinfo.cloud_metadata("http://127.0.0.1:9", timeout=0.5) is None


def _fake_sys(root: Path, files: dict[str, str]) -> Path:
    for rel, text in files.items():
        p = root / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(text + "\n")
    return root


def test_linux_host_info_from_sys(tmp_path: Path, monkeypatch) -> None:
    monkeypatch.setattr(sys, "platform", "linux")
    root = _fake_sys(
        tmp_path,
        {
            "sys/devices/system/cpu/cpu2/cpufreq/scaling_governor": "performance",
            "sys/devices/system/cpu/intel_pstate/no_turbo": "0",
            "sys/devices/system/cpu/smt/active": "1",
            "sys/devices/system/cpu/cpu2/topology/thread_siblings_list": "2,6",
            "sys/class/power_supply/AC/type": "Mains",
            "sys/class/power_supply/AC/online": "1",
        },
    )
    h = envinfo.host_info("taskset:2", cpu=2, sys_root=root, imds_url=None)
    assert h["cloud"] is None
    assert (h["governor"], h["turbo"], h["smt"], h["power"]) == ("performance", "on", "on", "ac")
    assert h["pinning"] == "taskset:2"
    assert envinfo.thread_siblings(2, root) == [2, 6]


def test_linux_unknowns_and_boost(tmp_path: Path, monkeypatch) -> None:
    monkeypatch.setattr(sys, "platform", "linux")
    root = _fake_sys(
        tmp_path,
        {
            "sys/devices/system/cpu/cpufreq/boost": "0",
            "sys/class/power_supply/BAT0/type": "Battery",
        },
    )
    h = envinfo.host_info("none", sys_root=root, imds_url=None)
    assert (h["governor"], h["turbo"], h["smt"], h["power"]) == (
        "unknown",
        "off",
        "unknown",
        "battery",
    )
    assert envinfo.thread_siblings(0, root) is None
    assert envinfo.thread_siblings(
        0,
        _fake_sys(
            tmp_path / "x", {"sys/devices/system/cpu/cpu0/topology/thread_siblings_list": "0-1"}
        ),
    ) == [0, 1]


@pytest.mark.parametrize(
    ("pmset", "power"),
    [
        ("Now drawing from 'AC Power'\n -InternalBattery-0 100%", "ac"),
        ("Now drawing from 'Battery Power'\n -InternalBattery-0 68%", "battery"),
        ("garbage", "unknown"),
    ],
)
def test_macos_power_from_pmset(monkeypatch, pmset: str, power: str) -> None:
    monkeypatch.setattr(sys, "platform", "darwin")
    h = envinfo.host_info("none (macOS QoS user-interactive)", pmset_output=pmset)
    assert h["power"] == power
    assert h["cloud"] is None
    assert h["governor"] == "unknown"


def test_qos_linux_affinity(tmp_path: Path, monkeypatch) -> None:
    monkeypatch.setattr(sys, "platform", "linux")
    f = tmp_path / "status"
    f.write_text("Name:\tpython\nCpus_allowed_list:\t2\n")
    assert qos.apply_qos_and_describe_pinning(f) == "affinity:2"
    f.write_text("Cpus_allowed_list:\t0-7\n")
    assert qos.apply_qos_and_describe_pinning(f) == "none (affinity 0-7)"
    assert qos.apply_qos_and_describe_pinning(tmp_path / "missing") == "unknown"


@pytest.mark.skipif(sys.platform != "darwin", reason="macOS QoS")
def test_qos_macos_request_succeeds() -> None:
    assert qos.apply_qos_and_describe_pinning() == "none (macOS QoS user-interactive)"


# ---- M4: Low Power Mode (macOS) ----

PMSET_G = """System-wide power settings:
Currently in use:
 standby              1
 lowpowermode         {value}
 sleep                1
"""


@pytest.mark.parametrize(
    ("settings", "expected"),
    [
        (PMSET_G.format(value=1), True),
        (PMSET_G.format(value=0), False),
        ("System-wide power settings:\n sleep 1\n", None),  # line missing (older macOS)
        (" powermode            1\n", True),  # Macs with High Power Mode: 1 is low
        (" powermode            0\n", False),
        (" powermode            2\n", False),  # high
        (" lowpowermode 0\n powermode 1\n", False),  # lowpowermode wins when both appear
        (None, None),  # pmset failed or is absent
    ],
)
def test_low_power_mode_from_pmset(settings: str | None, expected: bool | None) -> None:
    assert envinfo.low_power_mode(settings) is expected


def test_host_records_low_power_mode_on_macos_only(monkeypatch) -> None:
    monkeypatch.setattr(sys, "platform", "darwin")
    h = envinfo.host_info(
        "none", pmset_output="Now drawing from 'AC Power'", pmset_settings=PMSET_G.format(value=1)
    )
    assert h["low_power_mode"] is True and h["power"] == "ac"
    monkeypatch.setattr(sys, "platform", "linux")
    h = envinfo.host_info("none", imds_url=None, pmset_settings=PMSET_G.format(value=1))
    assert h["low_power_mode"] is None
