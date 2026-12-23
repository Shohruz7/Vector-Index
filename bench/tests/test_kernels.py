from __future__ import annotations

import pytest

import kernels


def row(ns: float, **extra) -> dict:
    return {"name": "x", "run_name": "l2_sq/neon/128", "run_type": "iteration",
            "time_unit": "ns", "cpu_time": ns} | extra  # fmt: skip


def test_summarise_keeps_every_repetition_and_ignores_aggregates():
    raw = {"benchmarks": [row(4.0), row(6.0), row(5.0), row(99.0, run_type="aggregate")]}
    assert kernels.summarise(raw) == {
        "l2_sq/neon/128": {"median_ns": 5.0, "spread": 0.4, "samples_ns": [4.0, 6.0, 5.0]}
    }


@pytest.mark.parametrize(
    "rows",
    [[], [row(1.0, time_unit="us")], [row(1.0, error_occurred=True, error_message="boom")]],
)
def test_summarise_rejects_unusable_output(rows):
    with pytest.raises(ValueError):
        kernels.summarise({"benchmarks": rows})
