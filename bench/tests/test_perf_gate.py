from __future__ import annotations

import pytest

import perf_gate


def counts(insert: int, search: int, kernel: str = "avx2") -> dict:
    return {"insert": (kernel, insert), "search": (kernel, search)}


def test_5_percent_passes_and_6_percent_fails():
    assert perf_gate.compare(counts(1000, 100), counts(1050, 90)) == []
    problems = perf_gate.compare(counts(1000, 100), counts(1000, 106))
    assert len(problems) == 1 and problems[0].startswith("search: +6.00%")


def test_changed_kernel_fails():
    assert len(perf_gate.compare(counts(10, 10), counts(10, 10, "avx512"))) == 2


def test_scalar_kernel_is_an_error():
    with pytest.raises(perf_gate.GateError, match="scalar"):
        perf_gate.parse_run("kernel=scalar\n", "Collected : 9", "search")


def test_parse_run():
    assert perf_gate.parse_run("kernel=avx2\n", "==1== Collected : 1234\n", "x") == ("avx2", 1234)


@pytest.mark.parametrize(
    ("out", "err"),
    [("kernel=avx2\n", "no count"), ("kernel=avx2\n", "Collected : 0"), ("", "Collected : 9")],
)
def test_missing_or_zero_counts_are_errors(out: str, err: str):
    with pytest.raises(perf_gate.GateError):
        perf_gate.parse_run(out, err, "search")
