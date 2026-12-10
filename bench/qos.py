"""Ask the OS for fast cores and describe where this process may run (ADR 0010).

Same strings as vindex::bench::apply_qos_and_describe_pinning (tools/bench_env.cpp):
- macOS: no hard pinning exists; QoS user-interactive is the strongest request for performance
  cores. "none (macOS QoS user-interactive)" or "none (macOS QoS request failed)".
- Linux: bench/sweep.py starts producers under `taskset`; this reports the allowed CPU list,
  "affinity:<cpu>" for a single CPU, else "none (affinity <list>)".
"""

from __future__ import annotations

import ctypes
import sys
from pathlib import Path

QOS_CLASS_USER_INTERACTIVE = 0x21  # <sys/qos.h>


def apply_qos_and_describe_pinning(status_file: Path = Path("/proc/self/status")) -> str:
    if sys.platform == "darwin":
        try:
            libc = ctypes.CDLL("/usr/lib/libSystem.B.dylib")
            fn = libc.pthread_set_qos_class_self_np
            fn.argtypes = [ctypes.c_uint, ctypes.c_int]
            fn.restype = ctypes.c_int
            ok = fn(QOS_CLASS_USER_INTERACTIVE, 0) == 0
        except (OSError, AttributeError):
            ok = False
        return "none (macOS QoS user-interactive)" if ok else "none (macOS QoS request failed)"
    try:
        lines = status_file.read_text().splitlines()
    except OSError:
        return "unknown"
    for line in lines:
        if line.startswith("Cpus_allowed_list:"):
            cpus = line.split(":", 1)[1].strip()
            return f"affinity:{cpus}" if cpus.isdigit() else f"none (affinity {cpus})"
    return "unknown"
