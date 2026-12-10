from __future__ import annotations

import pytest

import timing


class Script:
    """A pass function returning scripted durations."""

    def __init__(self, durations: list[float]) -> None:
        self.durations, self.calls = list(durations), 0

    def __call__(self) -> float:
        self.calls += 1
        return self.durations.pop(0)


def test_stable_point() -> None:
    r = timing.measure_qps(Script([1.0, 1.0, 1.0]), 100, timing.Sampling(runs=3))
    assert r == {
        "qps": {
            "median": 100.0,
            "samples": [100.0, 100.0, 100.0],
            "spread": 0.0,
            "reruns": 0,
            "earlier_samples": [],
        },
        "unstable": False,
    }


def test_noisy_attempt_is_resampled_and_kept() -> None:
    r = timing.measure_qps(Script([1, 2, 1, 1, 1, 1]), 100, timing.Sampling(runs=3))
    assert r["qps"]["reruns"] == 1
    assert r["qps"]["earlier_samples"] == [[100.0, 50.0, 100.0]]
    assert r["qps"]["median"] == 100.0
    assert not r["unstable"]


def test_unstable_after_max_reruns() -> None:
    r = timing.measure_qps(
        Script([1, 2] * 3), 10, timing.Sampling(runs=2, spread_threshold=0.1, max_reruns=2)
    )
    assert r["qps"]["reruns"] == 2
    assert len(r["qps"]["earlier_samples"]) == 2
    assert r["unstable"]
    assert r["qps"]["spread"] == pytest.approx(5.0 / 7.5)


def test_min_sample_seconds_repeats_the_query_set() -> None:
    s = Script([0.3] * 8)
    r = timing.measure_qps(s, 50, timing.Sampling(runs=2, min_sample_seconds=1.0))
    assert s.calls == 8
    assert r["qps"]["samples"][0] == pytest.approx(200 / 1.2)


def test_same_rules_as_the_cpp_side() -> None:
    # Spread exactly at the threshold is accepted (C++: spread <= threshold). 100, 100, 200 QPS:
    # median 100, spread exactly 1.0 (all exact in binary).
    r = timing.measure_qps(
        Script([1.0, 1.0, 0.5]), 100, timing.Sampling(runs=3, spread_threshold=1.0)
    )
    assert r["qps"]["spread"] == 1.0 and r["qps"]["reruns"] == 0
    r = timing.measure_qps(
        Script([1.0, 1.0, 0.5, 1.0, 1.0, 1.0]), 100, timing.Sampling(runs=3, spread_threshold=0.999)
    )
    assert r["qps"]["reruns"] == 1 and not r["unstable"]


def test_rejects_bad_input() -> None:
    with pytest.raises(ValueError):
        timing.measure_qps(Script([1.0]), 0, timing.Sampling())
    with pytest.raises(ValueError):
        timing.measure_qps(Script([1.0]), 1, timing.Sampling(runs=0))


def test_percentile_is_nearest_rank() -> None:
    v = sorted(float(x) for x in range(1, 101))
    assert timing.percentile(v, 50) == 50.0
    assert timing.percentile(v, 99) == 99.0
    assert timing.percentile([7.0], 99) == 7.0
