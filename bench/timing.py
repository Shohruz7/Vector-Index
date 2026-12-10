"""QPS sampling rules shared by every producer (bench/SCHEMA.md, schema v2).

Mirrors vindex::bench::measure_qps (tools/bench_run.cpp) so all libraries are timed alike:
- a sample runs the whole query set, repeating it until the sample lasts >= min_sample_seconds
  (at least once), and is queries * passes / seconds;
- an attempt is `runs` samples; if its spread (max - min) / median exceeds spread_threshold,
  the attempt is kept in earlier_samples and the point is resampled, at most max_reruns times;
- if the last attempt is still above the threshold, the point is marked unstable (and kept).
"""

from __future__ import annotations

import statistics
from collections.abc import Callable
from dataclasses import dataclass


@dataclass(frozen=True)
class Sampling:
    runs: int = 3
    min_sample_seconds: float = 0.0
    spread_threshold: float = 0.10
    max_reruns: int = 2


def measure_qps(one_pass: Callable[[], float], n_queries: int, sampling: Sampling) -> dict:
    """one_pass() runs the whole query set once and returns its duration in seconds.

    Returns {"qps": {...schema v2 qps...}, "unstable": bool}.
    """
    if sampling.runs < 1 or n_queries < 1:
        raise ValueError("measure_qps: runs and n_queries must be >= 1")
    earlier: list[list[float]] = []
    attempt = 0
    while True:
        samples = []
        for _ in range(sampling.runs):
            seconds, passes = one_pass(), 1
            while seconds < sampling.min_sample_seconds:
                seconds += one_pass()
                passes += 1
            samples.append(n_queries * passes / seconds)
        med = statistics.median(samples)
        spread = (max(samples) - min(samples)) / med
        if spread <= sampling.spread_threshold or attempt == sampling.max_reruns:
            return {
                "qps": {
                    "median": med,
                    "samples": samples,
                    "spread": spread,
                    "reruns": attempt,
                    "earlier_samples": earlier,
                },
                "unstable": spread > sampling.spread_threshold,
            }
        earlier.append(samples)
        attempt += 1


def percentile(sorted_values: list[float], p: float) -> float:
    """Nearest-rank percentile (same definition as tools/bench_run.cpp)."""
    import math

    rank = math.ceil(p / 100 * len(sorted_values))
    return sorted_values[min(max(rank, 1), len(sorted_values)) - 1]
