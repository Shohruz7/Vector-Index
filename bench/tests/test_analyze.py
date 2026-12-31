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


# ---- M4: Low Power Mode and the ablation report ----


@pytest.mark.parametrize(("value", "uncitable"), [(True, True), (False, False), (None, False)])
def test_low_power_mode_on_is_not_citable(tmp_path: Path, value, uncitable: bool) -> None:
    s = _session(tmp_path)
    s["session"]["hosts"][0]["low_power_mode"] = value
    reasons = analyze.citability(s)
    assert any("Low Power Mode was on" in r for r in reasons) is uncitable
    text, _ = analyze.report(s)
    assert "Low Power Mode not recorded" not in text  # recorded (even as null): no note


def test_unreadable_low_power_mode_on_macos_is_not_citable(tmp_path: Path) -> None:
    s = _session(tmp_path)
    s["session"]["hosts"][0]["low_power_mode"] = None
    assert analyze.citability(s) == []  # Linux (or no OS recorded): null is expected
    s["env"]["os"] = "Darwin 25.6.0"
    assert any("Low Power Mode unknown" in r for r in analyze.citability(s))
    s["session"]["hosts"][0]["low_power_mode"] = False
    assert analyze.citability(s) == []


def test_missing_low_power_mode_is_a_note_not_a_refusal(tmp_path: Path) -> None:
    s = _session(tmp_path)  # predates M4: no low_power_mode anywhere (like M3b)
    text, _ = analyze.report(s)
    assert "Low Power Mode not recorded (session predates M4)." in text
    assert "Not citable" not in text


def _variant_run(name: str, qps: list[float], spread: list[float], **kw) -> dict:
    run = {
        "name": "vindex",
        "library": {"name": "vindex", "version": "1", "build": None, "build_flags": None},
        "config": {"k": 10, "M": 16, "ef_construction": 200},
        "producer_env": {
            "git_commit": "abcdef0123",
            "git_dirty": False,
            "sanitizers": "",
            "build_type": "Release",
        },
        "build_seconds": kw.get("build", 100.0),
        "links_bytes": kw.get("links", 2**20),
        "points": [
            {
                "params": {"ef_search": ef},
                "recall_at_k": r,
                "qps": {"median": q, "spread": sp},
                "unstable": False,
                "search_stats": {"distance_computations": 10.0 * ef, "visited": 9.0 * ef,
                                 "hops": float(ef), "hops_per_layer": [float(ef)]},
            }
            for ef, r, q, sp in zip((32, 64), (0.94, 0.97), qps, spread, strict=True)
        ],
    }  # fmt: skip
    run["sweep_unit"] = f"vindex[{name}]-M16-efc200" if name else "vindex-M16-efc200"
    return run


def _ablation_session(tmp_path: Path) -> dict:
    s = _session(tmp_path)
    s["session"]["hosts"][0]["low_power_mode"] = False
    faiss = copy.deepcopy(s["runs"][4])
    faiss["points"][0]["search_stats"] = {"distance_computations": 250.0, "visited": None,
                                          "hops": 20.0}  # fmt: skip
    s["runs"] = [
        _variant_run("", [1000.0, 500.0], [0.02, 0.02]),
        # 10% slower at both ef, spreads 2-3%: a real difference.
        _variant_run("nested", [900.0, 450.0], [0.03, 0.02], build=110.0),
        # 1% and 4% faster with 5% spread: inside the noise.
        _variant_run("prefetch-all", [1010.0, 520.0], [0.05, 0.05]),
        faiss,
    ]
    return s


def test_variants_are_labelled_in_the_normal_report(tmp_path: Path) -> None:
    s = _ablation_session(tmp_path)
    keys = [analyze.library_key(r) for r in s["runs"]]
    assert keys == ["vindex", "vindex[nested]", "vindex[prefetch-all]", "faiss"]
    # The default is named by its unit, not its prefetch setting, which was "off" before M12b.
    for prefetch in ("off", "all"):
        assert analyze.library_key({**s["runs"][0], "variant": {"prefetch": prefetch}}) == "vindex"
    assert analyze.library_key({"library": {"name": "vindex"}}) == "vindex"  # M3: no unit


def test_ablation_ratios_and_verdicts(tmp_path: Path) -> None:
    text, data = analyze.ablation(_ablation_session(tmp_path), noise_floor=0.0)
    t = data[(16, 200)]
    assert t["nested"]["per_ef"][32]["ratio"] == pytest.approx(0.9)
    assert t["nested"]["per_ef"][32]["verdict"] == "slower"
    assert t["nested"]["build_ratio"] == pytest.approx(1.1)
    assert t["prefetch-all"]["per_ef"][32]["verdict"] == "same"
    assert t["prefetch-all"]["per_ef"][64]["ratio"] == pytest.approx(1.04)
    assert t["prefetch-all"]["per_ef"][64]["verdict"] == "same"  # 4% < 5% spread
    assert "| nested | 0.900 − | 0.900 − | 110.0 (1.10×) | 1.0 |" in text
    assert "| default | 1,000 | 500 |" in text
    assert "| faiss | 16 | 0.8000 | 250.0 | — | 20.0 |" in text
    assert "| vindex | 32 | 0.9400 | 320.0 | 288.0 | 32.0 |" in text
    assert "Not citable" not in text


def test_noise_floor_and_closing_default(tmp_path: Path) -> None:
    s = _ablation_session(tmp_path)
    # Default floor 0.04: nested's 10% gap still counts.
    _, data = analyze.ablation(s)
    assert data[(16, 200)]["nested"]["per_ef"][32]["verdict"] == "slower"
    assert data[(16, 200, "floor")] == {"floor": 0.04, "default_drift": None}
    # The default, run again at the end, came back 12% slower: the floor becomes 0.12 and the
    # 10% gap is no longer a measurable difference.
    end = _variant_run("default-end", [880.0, 500.0], [0.02, 0.02])
    s["runs"].insert(3, end)
    text, data = analyze.ablation(s)
    assert data[(16, 200, "floor")]["floor"] == pytest.approx(0.12)
    assert data[(16, 200)]["nested"]["per_ef"][32]["verdict"] == "same"
    assert "| default (again, at the end) | 0.880 | 1.000 |" in text
    assert "Noise floor 0.120: the larger of 0.040 and" in text


def test_ablation_keeps_grid_order(tmp_path: Path) -> None:
    s = _ablation_session(tmp_path)
    s["runs"][1], s["runs"][2] = s["runs"][2], s["runs"][1]  # prefetch-all before nested
    text, data = analyze.ablation(s)
    assert list(data[(16, 200)]) == ["", "prefetch-all", "nested"]
    assert text.index("| prefetch-all |") < text.index("| nested |")


def test_ablation_just_beyond_the_spread_is_a_verdict(tmp_path: Path) -> None:
    assert analyze._verdict(1.051, 0.05, 0.02) == "faster"
    assert analyze._verdict(1.05, 0.05, 0.02) == "same"  # at the spread: not measurable
    assert analyze._verdict(0.94, 0.02, 0.05) == "slower"


@pytest.mark.parametrize(
    ("mutate", "message"),
    [
        (lambda s: s["runs"].pop(0), "no default-variant run"),
        (
            lambda s: s["runs"][1]["points"][0].__setitem__("recall_at_k", 0.95),
            "identical results",
        ),
        (lambda s: s["runs"][2]["points"].pop(), "ef values differ"),
        (lambda s: s.__setitem__("runs", [s["runs"][3]]), "no vindex runs"),
    ],
)
def test_ablation_refuses_what_is_not_an_ablation(tmp_path: Path, mutate, message: str) -> None:
    s = _ablation_session(tmp_path)
    mutate(s)
    with pytest.raises(analyze.AblationError, match=message):
        analyze.ablation(s)


def test_ablation_marks_low_power_mode(tmp_path: Path) -> None:
    s = _ablation_session(tmp_path)
    s["session"]["hosts"][0]["low_power_mode"] = True
    text, _ = analyze.ablation(s)
    assert "**Not citable:** Low Power Mode was on for at least one invocation." in text


def _rounds_session(tmp_path: Path, nested: list[float], defaults: list[float]) -> dict:
    """Three rounds; the default's QPS swings by `defaults`, nested runs at `nested` x it."""
    s = _ablation_session(tmp_path)
    runs = []
    for rnd, (scale, d) in enumerate(zip(nested, defaults, strict=True), start=1):
        for variant, k in (("", 1.0), ("nested", scale)):
            r = _variant_run(variant, [1000.0 * d * k, 500.0 * d * k], [0.01, 0.01],
                             build=100.0 * d * (1.1 if variant else 1.0))  # fmt: skip
            r["sweep_round"] = rnd
            runs.append(r)
    s["runs"] = runs
    return s


def test_rounds_pair_within_each_round(tmp_path: Path) -> None:
    # The machine doubles in speed across rounds, nested is 10% slower in every round.
    s = _rounds_session(tmp_path, nested=[0.9, 0.9, 0.9], defaults=[1.0, 1.5, 2.0])
    text, data = analyze.ablation(s)
    c = data[(16, 200)]["nested"]["per_ef"][32]
    assert c["ratio"] == pytest.approx(0.9) and c["verdict"] == "slower"
    assert data[(16, 200)]["nested"]["build_ratios"] == pytest.approx([1.1, 1.1, 1.1])
    assert data[(16, 200, "default_swing")] == pytest.approx(1.0)
    assert "3 rounds" in text and "0.900 − [0.90–0.90]" in text


@pytest.mark.parametrize(
    ("nested", "verdict"),
    [
        ([1.10, 1.12, 0.98], "same"),  # one round disagrees
        ([1.03, 1.02, 1.03], "same"),  # consistent but inside the 4% floor
        ([1.08, 1.10, 1.06], "faster"),
    ],
)
def test_rounds_verdict_needs_every_round_and_the_floor(
    tmp_path: Path, nested: list[float], verdict: str
) -> None:
    s = _rounds_session(tmp_path, nested=nested, defaults=[1.0, 1.0, 1.0])
    _, data = analyze.ablation(s)
    assert data[(16, 200)]["nested"]["per_ef"][32]["verdict"] == verdict


def test_rounds_refuse_a_missing_round(tmp_path: Path) -> None:
    s = _rounds_session(tmp_path, nested=[0.9, 0.9, 0.9], defaults=[1.0, 1.0, 1.0])
    s["runs"].pop()  # nested, round 3
    with pytest.raises(analyze.AblationError, match="missing in round 3"):
        analyze.ablation(s)
