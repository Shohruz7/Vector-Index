from __future__ import annotations

import copy
import json
import math
from pathlib import Path

import pytest

import analyze
from analyze import Point


def pt(
    recall: float, qps: float, ef: int = 10, m: int = 16, efc: int = 200, lib: str = "x"
) -> Point:
    return Point(lib, recall, qps, m, efc, ef)


def test_dominated_points_are_dropped_and_frontier_is_sorted() -> None:
    pts = [pt(0.90, 1000), pt(0.85, 900), pt(0.96, 400), pt(0.96, 300), pt(0.99, 100)]
    front = analyze.frontier(pts)
    assert [(p.recall, p.qps) for p in front] == [(0.90, 1000), (0.96, 400), (0.99, 100)]


def test_tie_in_recall_keeps_the_faster_point() -> None:
    front = analyze.frontier([pt(0.95, 100, ef=1), pt(0.95, 200, ef=2)])
    assert [p.ef_search for p in front] == [2]


def test_interpolation_is_linear_in_log_qps() -> None:
    r = analyze.qps_at([pt(0.90, 1000), pt(1.00, 10)], 0.95)
    assert r.qps == pytest.approx(100.0)  # halfway in log10: 10**((3+1)/2)
    assert (r.low.recall, r.high.recall) == (0.90, 1.00)
    assert r.conservative.qps == 10


def test_exact_hit_is_returned_as_is() -> None:
    r = analyze.qps_at([pt(0.90, 1000), pt(0.95, 321), pt(0.99, 10)], 0.95)
    assert r.qps == 321 and r.low == r.high


def test_below_range_is_not_reached_and_never_extrapolated() -> None:
    r = analyze.qps_at([pt(0.80, 1000), pt(0.90, 500)], 0.95)
    assert not r.reached and r.conservative is None and r.max_recall == 0.90
    assert r.status == "not reached"


def test_above_range_is_not_reached_but_conservative_exists() -> None:
    r = analyze.qps_at([pt(0.97, 1000), pt(0.99, 500)], 0.95)
    assert not r.reached and r.status == "above range"
    assert r.conservative.qps == 1000


def test_single_point() -> None:
    assert analyze.qps_at([pt(0.95, 5)], 0.95).qps == 5
    assert not analyze.qps_at([pt(0.5, 5)], 0.95).reached
    with pytest.raises(ValueError):
        analyze.qps_at([], 0.95)


def test_interpolation_uses_the_nearest_frontier_points() -> None:
    pts = [pt(0.90, 1000), pt(0.94, 50), pt(1.00, 10)]  # all three are on the frontier
    assert len(analyze.frontier(pts)) == 3
    r = analyze.qps_at(pts, 0.95)
    assert r.low.recall == 0.94
    assert math.isclose(math.log10(r.qps), math.log10(50) + (1 / 6) * (1 - math.log10(50)))


def test_interpolation_ignores_a_dominated_point_between_the_brackets() -> None:
    # (0.96, 50) is dominated by (0.97, 80): interpolating through it would give a lower QPS.
    pts = [pt(0.90, 1000), pt(0.96, 50), pt(0.97, 80), pt(1.00, 10)]
    r = analyze.qps_at(pts, 0.95)
    assert (r.low.recall, r.high.recall) == (0.90, 0.97)
    t = (0.95 - 0.90) / (0.97 - 0.90)
    assert math.isclose(math.log10(r.qps), 3 + t * (math.log10(80) - 3))


# ---- report on a session document ----


def _session(tmp_path: Path) -> dict:
    def run(name: str, build, m: int, points: list[tuple[int, float, float]]) -> dict:
        return {
            "name": f"{name}-{m}",
            "library": {"name": name, "version": "1", "build": build, "build_flags": None},
            "config": {"k": 10, "M": m, "ef_construction": 200},
            "producer_env": {
                "git_commit": "abcdef0123",
                "git_dirty": False,
                **({"sanitizers": "", "build_type": "RelWithDebInfo"} if name == "vindex" else {}),
            },
            "points": [
                {
                    "params": {"ef_search": ef},
                    "recall_at_k": r,
                    "qps": {"median": q},
                    "unstable": False,
                }
                for ef, r, q in points
            ],
        }

    return {
        "name": "sweep-test",
        "dataset": {"name": "siftsmall", "n_base": 10000, "dims": 128, "n_queries": 100},
        "env": {
            "git_commit": "abcdef0123",
            "git_dirty": False,
            "cpu_model": "Test CPU",
            "arch": "arm64",
        },
        "host": {"cloud": None, "pinning": "none"},
        "config": {"grid_content": {"builds": {"M": [16, 32], "ef_construction": [200]}}},
        "session": {
            "complete": True,
            "drift": {"flagged": False, "max_change": 0.02, "threshold": 0.1},
            "resumes": [],
            "hosts": [{"power": "ac", "pinning": "none"}],
            "vindex_bench_built_by_sweep": True,
        },
        "runs": [
            run("vindex", None, 16, [(16, 0.90, 2000), (64, 1.0, 200)]),
            run("vindex", None, 32, [(16, 0.93, 1500)]),
            run("hnswlib", "shipped", 16, [(16, 0.90, 1000), (64, 1.0, 100)]),
            run("hnswlib", "portable", 16, [(16, 0.90, 900), (64, 1.0, 90)]),
            run("faiss-cpu", None, 16, [(16, 0.80, 3000), (64, 0.94, 300)]),
        ],
    }


def test_report_ratio_and_portable_rule(tmp_path: Path) -> None:
    s = _session(tmp_path)
    text, res = analyze.report(s)
    assert res["ratios"]["hnswlib-shipped"] == pytest.approx(
        res["results"]["vindex"].qps / res["results"]["hnswlib-shipped"].qps
    )
    assert "hnswlib-portable" not in res["ratios"]  # ran 1 of 2 configs
    assert "reference config" in text
    assert "| faiss | not reached |" in text
    assert "Not citable" not in text


def test_report_marks_uncitable_sessions(tmp_path: Path) -> None:
    s = _session(tmp_path)
    s["env"]["git_dirty"] = True
    s["session"]["drift"]["flagged"] = True
    text, _ = analyze.report(s)
    assert "**Not citable:** session finished on a dirty tree, drift check flagged." in text


@pytest.mark.parametrize(
    ("mutate", "reason"),
    [
        (lambda s: s["runs"][2]["producer_env"].update(git_dirty=True), "measured on a dirty tree"),
        (
            lambda s: s["runs"][4]["producer_env"].update(git_commit="0" * 10),
            "more than one commit",
        ),
        (lambda s: s["runs"][0]["producer_env"].update(sanitizers="thread"), "sanitizer build"),
        (lambda s: s["runs"][0]["producer_env"].pop("sanitizers"), "sanitizer build"),
        (
            lambda s: s["runs"][0]["producer_env"].update(build_type="Debug"),
            "not an optimised build",
        ),
        (lambda s: s["session"].update(vindex_bench_built_by_sweep=False), "not built by sweep.py"),
        (
            lambda s: s["session"]["hosts"].append({"power": "battery", "pinning": "none"}),
            "battery",
        ),
        (
            lambda s: s["session"]["hosts"].append({"power": "ac", "pinning": "taskset:1"}),
            "pinning changed",
        ),
        (lambda s: s["env"].update(cpu_model="unknown"), "CPU model unknown"),
    ],
)
def test_every_runs_provenance_is_checked(tmp_path: Path, mutate, reason: str) -> None:
    """A resumed session can look clean at the end while its runs are not (review B2)."""
    s = _session(tmp_path)
    assert analyze.citability(s) == []
    mutate(s)
    assert any(reason in r for r in analyze.citability(s))


def test_unstable_bracketing_point_is_marked_and_uncitable(tmp_path: Path) -> None:
    s = _session(tmp_path)
    s["runs"][0]["points"][1]["unstable"] = True  # vindex ef=64, the upper bracket
    text, _ = analyze.report(s)
    assert "(1.0000, unstable)" in text
    assert "vindex's interpolation uses an unstable point" in text


def test_full_portable_grid_gets_a_ratio(tmp_path: Path) -> None:
    s = _session(tmp_path)
    extra = copy.deepcopy(s["runs"][3])
    extra["config"]["M"] = 32
    s["runs"].append(extra)
    _, res = analyze.report(s)
    assert "hnswlib-portable" in res["ratios"]


def test_plots_are_written(tmp_path: Path) -> None:
    s = _session(tmp_path)
    paths = analyze.plot(s, tmp_path / "img")
    assert [p.name for p in paths] == ["sweep-test-frontier.png", "sweep-test-m16-efc200.png"]
    assert all(p.stat().st_size > 10_000 for p in paths)


def test_main_rejects_a_run_file(tmp_path: Path) -> None:
    bad = tmp_path / "x.json"
    bad.write_text(json.dumps({"schema_version": 2, "kind": "nope"}))
    assert analyze.main([str(bad)]) == 2
