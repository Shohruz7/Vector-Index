"""Turns one sweep session file into the ADR 0010 comparison: frontiers, QPS at the target recall,
ratios, a markdown table and two plots.

    uv run python analyze.py results/sweep-sift1m-sift1m-full-<date>-<sha>.json [--plots DIR]

Rules (ADR 0010):
- A library's frontier pools every point of every build it ran. A point stays on the frontier
  when no other point has equal-or-higher recall with equal-or-higher QPS (and differs in one).
- QPS at the target recall is interpolated linearly in (recall, log10 QPS) between the two
  frontier points that bracket it; an exact hit is returned as is. Outside the frontier's
  recall range it is "not reached": never extrapolated.
- Next to it, the conservative value: the fastest measured point at or above the target.
- Ratios: vindex / hnswlib-shipped is the headline; vindex / hnswlib-portable only when the
  portable build ran its full grid (on arm64 it runs one reference config, ADR 0010
  Amendment 1). FAISS is reported for reference, never used in a ratio.
- Points flagged `unstable` are kept and marked; a session that is incomplete, drift-flagged,
  from a dirty tree, or with macOS Low Power Mode on is labelled "not citable" in the output.

--ablation (M4) reads a session of vindex variants instead (bench/grids/sift1m-ablation.json):
- Variants return identical ids (sweep.py checks this at merge), so they are compared at equal
  ef, which is equal recall (ADR 0010). Each ratio is variant QPS / default QPS at one ef.
- A verdict says "faster" or "slower" only when the gap is larger than both points' own QPS
  spreads and than the noise floor; otherwise "no measurable difference". The floor is the larger
  of --noise-floor (default 0.04: above M3b's between-run noise, where two builds of the same
  hnswlib code differed by up to 3.1% and the median sample spread was 3.4%) and the default's
  own start-to-end change in this session (sweep.py runs the default again after the variants).
"""

from __future__ import annotations

import argparse
import itertools
import json
import math
import sys
from dataclasses import dataclass
from pathlib import Path

import schema

TARGET = 0.95
NOISE_FLOOR = 0.04  # see the module docstring
CLOSING = "default-end"  # sweep.py's unit for the default run again after the variants
HEADLINE_BASELINE = "hnswlib-shipped"
LIBRARY_ORDER = ("vindex", "hnswlib-shipped", "hnswlib-portable", "faiss")
# Fixed categorical order, validated light-mode slots 1-4 (dataviz reference palette); the
# colours follow the library, never its rank.
COLORS = {
    "vindex": "#257de0",
    "hnswlib-shipped": "#f47230",
    "hnswlib-portable": "#00b894",
    "faiss": "#f2a600",
}
MARKERS = {"vindex": "o", "hnswlib-shipped": "s", "hnswlib-portable": "D", "faiss": "^"}
LINESTYLES = {"vindex": "-", "hnswlib-shipped": "--", "hnswlib-portable": ":", "faiss": "-."}


@dataclass(frozen=True)
class Point:
    library: str
    recall: float
    qps: float
    m: int
    ef_construction: int
    ef_search: int
    unstable: bool = False

    @property
    def params(self) -> str:
        return f"M={self.m} efC={self.ef_construction} ef={self.ef_search}"


def variant_name(run: dict) -> str:
    """ "" for the default vindex graph (or a run without a variant field); else the one thing
    the variant changes, as in sweep.py's unit keys: nested, unordered, bitset, prefetch-next."""
    if run.get("sweep_unit", "").startswith("vindex[default-end]"):
        return CLOSING  # the default, run again after the variants
    for kernel in ("scalar", "avx2"):  # the default graph on a named kernel
        if run.get("sweep_unit", "").startswith(f"vindex[{kernel}]"):
            return kernel
    v = run.get("variant") or {}
    if v.get("links", "flat") != "flat":
        return v["links"]
    if v.get("visited", "generation") != "generation":
        return v["visited"]
    if v.get("prefetch", "off") != "off":
        return f"prefetch-{v['prefetch']}"
    return ""


def library_key(run: dict) -> str:
    lib = run["library"]
    if lib["name"] == "hnswlib":
        return f"hnswlib-{lib['build']}" if lib.get("build") else "hnswlib"
    if lib["name"].startswith("faiss"):
        return "faiss"
    if lib["name"] == "vindex" and variant_name(run):
        return f"vindex[{variant_name(run)}]"
    return lib["name"]


def low_power_note(session: dict) -> str | None:
    """A note when no invocation recorded Low Power Mode (sessions before M4)."""
    hosts = session["session"].get("hosts") or [session["host"]]
    if all("low_power_mode" not in h for h in hosts):
        return "Low Power Mode not recorded (session predates M4)."
    return None


def points_by_library(session: dict) -> dict[str, list[Point]]:
    out: dict[str, list[Point]] = {}
    for run in session["runs"]:
        key = library_key(run)
        cfg = run["config"]
        for p in run["points"]:
            out.setdefault(key, []).append(
                Point(
                    key,
                    p["recall_at_k"],
                    p["qps"]["median"],
                    cfg["M"],
                    cfg["ef_construction"],
                    p["params"]["ef_search"],
                    bool(p.get("unstable")),
                )
            )
    return out


def frontier(points: list[Point]) -> list[Point]:
    """Pareto frontier (maximise recall and QPS), sorted by recall ascending."""
    best: list[Point] = []
    for p in sorted(points, key=lambda p: (-p.recall, -p.qps)):
        if not best or p.qps > best[-1].qps:
            best.append(p)
    return best[::-1]


@dataclass(frozen=True)
class AtTarget:
    qps: float | None  # interpolated; None = not reached
    low: Point | None  # bracketing frontier points (equal when exact)
    high: Point | None
    conservative: Point | None  # fastest measured point with recall >= target
    max_recall: float

    @property
    def reached(self) -> bool:
        return self.qps is not None

    @property
    def status(self) -> str:
        """'ok', 'not reached' (frontier tops out below target) or 'above range' (every
        point is already above it: the grid needs a smaller ef to bracket the target)."""
        if self.reached:
            return "ok"
        return "above range" if self.conservative is not None else "not reached"


def qps_at(points: list[Point], target: float = TARGET) -> AtTarget:
    front = frontier(points)
    if not front:
        raise ValueError("no points")
    above = [p for p in points if p.recall >= target]
    conservative = max(above, key=lambda p: p.qps) if above else None
    max_recall = front[-1].recall
    for p in front:
        if p.recall == target:
            return AtTarget(p.qps, p, p, conservative, max_recall)
    for lo, hi in itertools.pairwise(front):
        if lo.recall < target < hi.recall:
            t = (target - lo.recall) / (hi.recall - lo.recall)
            log_qps = math.log10(lo.qps) + t * (math.log10(hi.qps) - math.log10(lo.qps))
            return AtTarget(10**log_qps, lo, hi, conservative, max_recall)
    return AtTarget(None, None, None, conservative, max_recall)


def portable_has_full_grid(session: dict) -> bool:
    grid = session["config"]["grid_content"]
    full = len(grid["builds"]["M"]) * len(grid["builds"]["ef_construction"])
    runs = [r for r in session["runs"] if library_key(r) == "hnswlib-portable"]
    return len(runs) == full


def citability(session: dict, at_target: dict[str, AtTarget] | None = None) -> list[str]:
    """Reasons the session may not be cited (ADR 0010); empty when it may. Checks every run's
    own provenance, not just the invocation that finished the session: a resumed session can
    otherwise mix code states, binaries or power sources and still look clean."""
    reasons = []
    ses, env = session["session"], session["env"]
    commit = env.get("git_commit")
    if env.get("git_dirty") is not False:
        reasons.append("session finished on a dirty tree")
    runs = session["runs"]
    if any(r["producer_env"].get("git_dirty") is not False for r in runs):
        reasons.append("a run was measured on a dirty tree")
    if any(r["producer_env"].get("git_commit") != commit for r in runs):
        reasons.append("runs from more than one commit")
    if env.get("cpu_model", "unknown") == "unknown":
        reasons.append("CPU model unknown")
    vindex = [r for r in runs if r["library"]["name"] == "vindex"]  # every variant
    if vindex:
        if not ses.get("vindex_bench_built_by_sweep"):
            reasons.append("vindex-bench not built by sweep.py (binary may not match the commit)")
        if any(r["producer_env"].get("sanitizers", "missing") != "" for r in vindex):
            reasons.append("vindex-bench is a sanitizer build (or does not record its sanitizers)")
        if any(
            r["producer_env"].get("build_type") not in ("Release", "RelWithDebInfo") for r in vindex
        ):
            reasons.append("vindex-bench is not an optimised build")
    if not ses["complete"]:
        reasons.append("session incomplete")
    if ses["drift"]["flagged"]:
        reasons.append("drift check flagged")
    hosts = ses.get("hosts") or [session["host"]]
    if any(h.get("power") == "battery" for h in hosts):
        reasons.append("ran on battery for at least one invocation")
    if any(h.get("low_power_mode") is True for h in hosts):
        reasons.append("Low Power Mode was on for at least one invocation")
    on_mac = str(env.get("os", "")).startswith("Darwin")
    if on_mac and any("low_power_mode" in h and h["low_power_mode"] is None for h in hosts):
        reasons.append("Low Power Mode unknown for at least one invocation (pmset unreadable)")
    if len({h.get("pinning") for h in hosts}) > 1:
        reasons.append("pinning changed between invocations")
    for lib, r in (at_target or {}).items():
        if any(p is not None and p.unstable for p in (r.low, r.high)):
            reasons.append(f"{lib}'s interpolation uses an unstable point")
    return reasons


def _fmt_qps(r: AtTarget) -> str:
    return r.status if r.qps is None else f"{r.qps:,.0f}"


def report(session: dict, target: float = TARGET) -> tuple[str, dict]:
    """Markdown report and the per-library results it was made from."""
    by_lib = points_by_library(session)
    libs = [lib for lib in LIBRARY_ORDER if lib in by_lib] + sorted(
        set(by_lib) - set(LIBRARY_ORDER)
    )
    results = {lib: qps_at(by_lib[lib], target) for lib in libs}
    env, host, ds = session["env"], session["host"], session["dataset"]
    cloud = host.get("cloud") or {}
    machine = cloud.get("instance_type") or env.get("cpu_model", "unknown")
    lines = [
        f"## {session['name']}: QPS at recall@{session['runs'][0]['config']['k']} = {target}",
        "",
        (
            f"{ds['name']} ({ds['n_base']:,} x {ds['dims']}, {ds['n_queries']:,} queries) on "
            f"{machine}, {env.get('arch')}, single thread, commit {env.get('git_commit', '')[:7]}."
        ),
        (
            f"Pinning: {host.get('pinning')}. Drift max change "
            f"{session['session']['drift']['max_change']:.3f} "
            f"(threshold {session['session']['drift']['threshold']})."
        ),
    ]
    resumes = len(session["session"].get("resumes", []))
    if resumes:
        lines.append(f"Resumed {resumes} time(s); every run's provenance is checked below.")
    reasons = citability(session, results)
    if reasons:
        lines.append(f"**Not citable:** {', '.join(reasons)}.")
    if note := low_power_note(session):
        lines.append(note)
    lines += [
        "",
        "| Library | QPS @ target (interpolated) | Between | Fastest measured ≥ target | Max recall |",
        "|---|---|---|---|---|",
    ]
    for lib in libs:
        r = results[lib]

        def tag(p: Point) -> str:
            return f"{p.params} ({p.recall:.4f}{', unstable' if p.unstable else ''})"

        between = (
            f"{tag(r.low)} – {tag(r.high)}"
            if r.low and r.high and r.low != r.high
            else (f"exact: {r.low.params}" if r.low else "—")
        )
        cons = (
            f"{r.conservative.qps:,.0f} at {r.conservative.recall:.4f} ({r.conservative.params})"
            + (" unstable" if r.conservative.unstable else "")
            if r.conservative
            else "—"
        )
        lines.append(f"| {lib} | {_fmt_qps(r)} | {between} | {cons} | {r.max_recall:.4f} |")
    ratios = {}
    vin = results.get("vindex")
    baselines = [HEADLINE_BASELINE]
    if "hnswlib-portable" in results and portable_has_full_grid(session):
        baselines.append("hnswlib-portable")
    lines.append("")
    for base in baselines:
        b = results.get(base)
        if vin and vin.reached and b and b.reached:
            ratios[base] = vin.qps / b.qps
            lines.append(f"- vindex / {base}: **{ratios[base]:.2f}×**")
        elif vin and b:
            why = "; ".join(
                f"{name}: {res.status}"
                for name, res in (("vindex", vin), (base, b))
                if not res.reached
            )
            lines.append(f"- vindex / {base}: not computable at {target} ({why})")
    if "hnswlib-portable" in results and "hnswlib-portable" not in baselines:
        lines.append(
            "- hnswlib-portable ran only its reference config here (ADR 0010 Amendment 1): "
            "shown, not used in a ratio."
        )
    unstable = sum(p.unstable for pts in by_lib.values() for p in pts)
    if unstable:
        lines.append(
            f"- {unstable} point(s) are marked unstable (spread above threshold after reruns)."
        )
    return "\n".join(lines) + "\n", {"results": results, "ratios": ratios, "libraries": libs}


def plot(session: dict, out_dir: Path, target: float = TARGET) -> list[Path]:
    """Recall-vs-QPS frontiers, and the same-config view (M=16, efC=200). PNGs, 200 dpi."""
    import matplotlib

    matplotlib.use("Agg")
    import matplotlib.pyplot as plt

    by_lib = points_by_library(session)
    libs = [lib for lib in LIBRARY_ORDER if lib in by_lib]
    out_dir.mkdir(parents=True, exist_ok=True)
    stem = Path(session.get("_source", session["name"])).stem
    text, grid = "#333333", "#e6e6e6"
    paths = []

    def kfmt(v: float, _pos: object = None) -> str:
        if v >= 1000:
            return f"{v / 1000:g}k"
        return f"{v:g}"

    def frame(ax, title: str) -> None:
        from matplotlib.ticker import FuncFormatter, LogLocator, NullFormatter

        ax.set_yscale("log")
        ax.yaxis.set_major_locator(LogLocator(base=10, subs=(1.0, 2.0, 5.0)))
        ax.yaxis.set_major_formatter(FuncFormatter(kfmt))
        ax.yaxis.set_minor_formatter(NullFormatter())
        ax.set_xlabel(f"recall@{session['runs'][0]['config']['k']}", color=text)
        ax.set_ylabel("queries per second (log scale)", color=text)
        ax.set_title(title, color=text, fontsize=11, loc="left", pad=10)
        ax.grid(True, which="major", color=grid, linewidth=0.8)
        ax.axvline(target, color="#9c9c9c", linewidth=1, linestyle=(0, (4, 3)), zorder=0)
        ax.text(target, 0.015, f" target {target}", transform=ax.get_xaxis_transform(),
                color="#6b6b6b", fontsize=8, va="bottom", ha="left")  # fmt: skip
        for side in ("top", "right"):
            ax.spines[side].set_visible(False)
        for side in ("left", "bottom"):
            ax.spines[side].set_color("#9c9c9c")
        ax.tick_params(colors=text, labelsize=8)

    def label_ends(ax, ends: list[tuple[str, float]]) -> None:
        """Names at the right margin, level with each line's last point, pushed apart in
        log space so two lines that end together never overprint."""
        lo, hi = (math.log10(v) for v in ax.get_ylim())
        gap = 0.055 * (hi - lo)
        placed: list[tuple[str, float, float]] = []
        for lib, y in sorted(ends, key=lambda e: e[1]):
            ly = math.log10(y)
            if placed and ly - placed[-1][2] < gap:
                ly = placed[-1][2] + gap
            placed.append((lib, y, ly))
        for lib, _y, ly in placed:
            ax.annotate(lib, xy=(1.0, 10**ly), xycoords=("axes fraction", "data"),
                        xytext=(6, 0), textcoords="offset points", color=text, fontsize=8,
                        va="center", annotation_clip=False)  # fmt: skip

    views = [
        ("frontier", "Each library's best recall/QPS trade-off (all builds pooled)",
         lambda lib: frontier(by_lib[lib])),
        ("m16-efc200", "Same build for every library: M=16, efC=200, ef swept",
         lambda lib: sorted((p for p in by_lib[lib] if (p.m, p.ef_construction) == (16, 200)),
                            key=lambda p: p.recall)),
    ]  # fmt: skip
    for suffix, title, select in views:
        fig, ax = plt.subplots(figsize=(7.5, 4.6), dpi=200)
        ends = []
        for lib in libs:
            pts = select(lib)
            if not pts:
                continue
            ends.append((lib, pts[-1].qps))
            ax.plot([p.recall for p in pts], [p.qps for p in pts],
                    color=COLORS.get(lib, "#6b6b6b"), linestyle=LINESTYLES.get(lib, "-"),
                    linewidth=1.6, marker=MARKERS.get(lib, "o"), markersize=4.5,
                    markeredgecolor="white", markeredgewidth=0.8, label=lib)  # fmt: skip
        frame(ax, title)
        ax.legend(frameon=False, fontsize=8, labelcolor=text, loc="lower left")
        fig.tight_layout(rect=(0, 0, 0.84, 1))
        label_ends(ax, ends)
        path = out_dir / f"{stem}-{suffix}.png"
        fig.savefig(path)
        plt.close(fig)
        paths.append(path)
    return paths


class AblationError(ValueError):
    pass


def _verdict(ratio: float, spread_variant: float, spread_default: float, floor: float = 0.0) -> str:
    gap = abs(ratio - 1.0)
    if gap <= max(spread_variant, spread_default, floor) + 1e-12:  # a gap at the bound is noise
        return "same"  # "no measurable difference"
    return "faster" if ratio > 1.0 else "slower"


def _median(xs: list[float]) -> float:
    xs = sorted(xs)
    mid = len(xs) // 2
    return xs[mid] if len(xs) % 2 else (xs[mid - 1] + xs[mid]) / 2


def ablation_rounds(session: dict, noise_floor: float = NOISE_FLOOR) -> tuple[str, dict]:
    """Round-robin ablation (ADR 0010 Amendment 3): each variant is compared with the default
    of the same round. A verdict needs every round's ratio on the same side of 1 and the
    median ratio's gap above the noise floor; otherwise "no measurable difference"."""
    runs = [r for r in session["runs"] if r["library"]["name"] == "vindex"]
    lines = [
        f"## {session['name']}: vindex ablation, round robin (paired within each round)",
        "",
        (
            f"{session['dataset']['name']} on {session['env'].get('cpu_model', 'unknown')}, "
            f"{session['env'].get('arch')}, single thread, "
            f"commit {session['env'].get('git_commit', '')[:7]}."
        ),
    ]
    reasons = citability(session)
    if reasons:
        lines.append(f"**Not citable:** {', '.join(reasons)}.")
    data: dict = {}
    for m, efc in sorted({(r["config"]["M"], r["config"]["ef_construction"]) for r in runs}):
        cell: dict[tuple[str, int], dict] = {}
        for r in runs:
            if (r["config"]["M"], r["config"]["ef_construction"]) == (m, efc):
                cell[(variant_name(r), r.get("sweep_round", 1))] = r
        rounds = sorted({rnd for _, rnd in cell})
        names = list(dict.fromkeys(n for n, _ in cell))  # first round's order
        for n in names:
            for rnd in rounds:
                if (n, rnd) not in cell:
                    raise AblationError(f"M={m} efC={efc}: {n or 'default'} missing in round {rnd}")
        if "" not in names:
            raise AblationError(f"M={m} efC={efc}: no default-variant run to compare with")
        pts = {key: {p["params"]["ef_search"]: p for p in r["points"]} for key, r in cell.items()}
        efs = sorted(pts[("", rounds[0])])
        recall = {ef: pts[("", rounds[0])][ef]["recall_at_k"] for ef in efs}
        for key, by_ef in pts.items():
            if sorted(by_ef) != efs or any(by_ef[ef]["recall_at_k"] != recall[ef] for ef in efs):
                raise AblationError(
                    f"{key[0] or 'default'} round {key[1]}: ef values or recall differ from the "
                    "default's; variants must return identical results"
                )
        table = {}
        for n in names:
            per_ef = {}
            for ef in efs:
                ratios = [
                    pts[(n, rnd)][ef]["qps"]["median"] / pts[("", rnd)][ef]["qps"]["median"]
                    for rnd in rounds
                ]
                med = _median(ratios)
                verdict = "same"
                if all(x > 1 for x in ratios) and med - 1 > noise_floor:
                    verdict = "faster"
                elif all(x < 1 for x in ratios) and 1 - med > noise_floor:
                    verdict = "slower"
                per_ef[ef] = {
                    "ratios": ratios,
                    "ratio": med,
                    "verdict": verdict,
                    "qps": _median([pts[(n, rnd)][ef]["qps"]["median"] for rnd in rounds]),
                }
            build = _median([cell[(n, rnd)]["build_seconds"] for rnd in rounds])
            table[n] = {
                "per_ef": per_ef,
                "build_seconds": build,
                "build_ratios": [
                    cell[(n, rnd)]["build_seconds"] / cell[("", rnd)]["build_seconds"]
                    for rnd in rounds
                ],
                "links_bytes": cell[(n, rounds[0])].get("links_bytes"),
            }
        data[(m, efc)] = table
        default_qps = {ef: [pts[("", rnd)][ef]["qps"]["median"] for rnd in rounds] for ef in efs}
        swing = max(max(v) / min(v) - 1 for v in default_qps.values())
        lines += [
            "",
            f"### M={m}, efC={efc}: {len(rounds)} rounds",
            "",
            (
                "Median over rounds of (variant QPS / same-round default QPS), with the range "
                f"of the per-round ratios. + faster, − slower: every round agrees and the median "
                f"gap exceeds {noise_floor:.2f}; = no measurable difference."
            ),
            "",
            "| Variant | "
            + " | ".join(f"ef {ef}" for ef in efs)
            + " | Build (ratio) | Links MiB |",
            "|---|" + "---|" * len(efs) + "---|---|",
        ]
        mark = {"faster": "+", "slower": "−", "same": "="}
        for n in names:
            row = table[n]
            if n == "":
                cells = [f"{row['per_ef'][ef]['qps']:,.0f}" for ef in efs]
                build = f"{row['build_seconds']:.1f} s"
            else:
                cells = [
                    f"{c['ratio']:.3f} {mark[c['verdict']]} "
                    f"[{min(c['ratios']):.2f}–{max(c['ratios']):.2f}]"
                    for c in (row["per_ef"][ef] for ef in efs)
                ]
                br = row["build_ratios"]
                build = f"{row['build_seconds']:.1f} s ({_median(br):.2f}×)"
            links = f"{row['links_bytes'] / 2**20:,.1f}" if row["links_bytes"] else "—"
            lines.append(f"| {n or 'default'} | " + " | ".join(cells) + f" | {build} | {links} |")
        lines += [
            "",
            (
                f"Default row: median QPS over rounds. The default itself varied by up to "
                f"{swing:.1%} across rounds; pairing within a round removes most of that."
            ),
            "Recall at each ef (identical for every variant and round): "
            + ", ".join(f"ef {ef}: {recall[ef]:.4f}" for ef in efs)
            + ".",
        ]
        data[(m, efc, "default_swing")] = swing
        lines += _work_table(
            [("vindex", cell[("", rounds[0])])]
            + [
                ("faiss", f)
                for f in session["runs"]
                if library_key(f) == "faiss"
                and (f["config"]["M"], f["config"]["ef_construction"]) == (m, efc)
            ]
        )
    return "\n".join(lines) + "\n", data


def _work_table(rows: list[tuple[str, dict]]) -> list[str]:
    """Mean work per query for each (library, run); empty when no run has counters."""
    if not any(p.get("search_stats") for _, r in rows for p in r["points"]):
        return []
    out = [
        "",
        (
            "Mean work per query (untimed counting pass). Same definitions as FAISS 1.16.1's "
            "hnsw_stats (greedy-sweep and newly visited layer-0 distances; one hop per "
            "neighbour-list scan), except that vindex also counts the entry-point distance "
            "(+1 per query). FAISS does not count visited nodes:"
        ),
        "",
        "| Library | ef | Recall | Distances | Visited | Hops |",
        "|---|---|---|---|---|---|",
    ]
    for lib, r in rows:
        for p in r["points"]:
            st = p.get("search_stats")
            if not st:
                continue
            visited = "—" if st.get("visited") is None else f"{st['visited']:,.1f}"
            out.append(
                f"| {lib} | {p['params']['ef_search']} | {p['recall_at_k']:.4f} | "
                f"{st['distance_computations']:,.1f} | {visited} | {st['hops']:,.1f} |"
            )
    return out


def ablation(session: dict, noise_floor: float = NOISE_FLOOR) -> tuple[str, dict]:
    """Markdown ablation report (M4) and the numbers behind it, keyed by variant name."""
    if any(r.get("sweep_round", 1) > 1 for r in session["runs"]):
        return ablation_rounds(session, noise_floor)
    runs = [r for r in session["runs"] if r["library"]["name"] == "vindex"]
    faiss = [r for r in session["runs"] if library_key(r) == "faiss"]
    builds = sorted({(r["config"]["M"], r["config"]["ef_construction"]) for r in runs})
    if not runs:
        raise AblationError("no vindex runs in this session")
    lines = [
        f"## {session['name']}: vindex ablation (each variant vs the default, equal ef)",
        "",
        (
            f"{session['dataset']['name']} on {session['env'].get('cpu_model', 'unknown')}, "
            f"{session['env'].get('arch')}, single thread, "
            f"commit {session['env'].get('git_commit', '')[:7]}."
        ),
    ]
    reasons = citability(session)
    if reasons:
        lines.append(f"**Not citable:** {', '.join(reasons)}.")
    if note := low_power_note(session):
        lines.append(note)
    data: dict = {}
    for m, efc in builds:
        mine = {
            variant_name(r): r
            for r in runs
            if (r["config"]["M"], r["config"]["ef_construction"]) == (m, efc)
        }
        if "" not in mine:
            raise AblationError(f"M={m} efC={efc}: no default-variant run to compare with")
        base = mine[""]
        base_pts = {p["params"]["ef_search"]: p for p in base["points"]}
        efs = sorted(base_pts)
        order = [""] + [n for n in mine if n not in ("", CLOSING)]  # grid (run) order
        if CLOSING in mine:
            order.append(CLOSING)
        # How far the default itself moved between the start and the end of the variants.
        drift = (
            max(
                abs(p["qps"]["median"] / base_pts[p["params"]["ef_search"]]["qps"]["median"] - 1)
                for p in mine[CLOSING]["points"]
            )
            if CLOSING in mine
            else None
        )
        floor = max(noise_floor, drift or 0.0)
        table = {}
        for name in order:
            r = mine[name]
            pts = {p["params"]["ef_search"]: p for p in r["points"]}
            if sorted(pts) != efs:
                raise AblationError(f"{library_key(r)}: ef values differ from the default's")
            per_ef = {}
            for ef in efs:
                p, b = pts[ef], base_pts[ef]
                if p["recall_at_k"] != b["recall_at_k"]:
                    raise AblationError(
                        f"{library_key(r)} ef={ef}: recall {p['recall_at_k']} differs from the "
                        f"default's {b['recall_at_k']}; variants must return identical results"
                    )
                ratio = p["qps"]["median"] / b["qps"]["median"]
                per_ef[ef] = {
                    "qps": p["qps"]["median"],
                    "ratio": ratio,
                    "verdict": _verdict(ratio, p["qps"]["spread"], b["qps"]["spread"], floor),
                    "unstable": bool(p.get("unstable")),
                }
            build_ratio = (
                r["build_seconds"] / base["build_seconds"]
                if r.get("build_seconds") and base.get("build_seconds")
                else None
            )
            table[name] = {
                "per_ef": per_ef,
                "build_seconds": r.get("build_seconds"),
                "build_ratio": build_ratio,
                "links_bytes": r.get("links_bytes"),
                "peak_rss_bytes": r.get("peak_rss_bytes"),
            }
        data[(m, efc)] = table
        data[(m, efc, "floor")] = {"floor": floor, "default_drift": drift}

        def label(name: str) -> str:
            return {"": "default", CLOSING: "default (again, at the end)"}.get(name, name)

        lines += [
            "",
            f"### M={m}, efC={efc}",
            "",
            (
                "QPS ratio to the default at each ef: + faster, − slower (only when the gap "
                "exceeds both points' spreads and the noise floor), = no measurable difference; "
                "! unstable point."
            ),
            "",
            "| Variant | "
            + " | ".join(f"ef {ef}" for ef in efs)
            + " | Build s (ratio) | Links MiB |",
            "|---|" + "---|" * len(efs) + "---|---|",
        ]
        floor_note = (
            f"Noise floor {floor:.3f}: the larger of {noise_floor:.3f} and the default's "
            + (
                f"start-to-end change in this session ({drift:.3f})."
                if drift is not None
                else "start-to-end change (not measured: no closing default run)."
            )
        )
        mark = {"faster": "+", "slower": "−", "same": "="}
        for name in order:
            row = table[name]
            cells = []
            for ef in efs:
                c = row["per_ef"][ef]
                flag = "!" if c["unstable"] else ""
                if name == "":
                    cells.append(f"{c['qps']:,.0f}{flag}")
                elif name == CLOSING:  # the drift measurement itself: no verdict
                    cells.append(f"{c['ratio']:.3f}{flag}")
                else:
                    cells.append(f"{c['ratio']:.3f} {mark[c['verdict']]}{flag}")
            build = (
                f"{row['build_seconds']:.1f}"
                + (f" ({row['build_ratio']:.2f}×)" if name and row["build_ratio"] else "")
                if row["build_seconds"] is not None
                else "—"
            )
            links = f"{row['links_bytes'] / 2**20:,.1f}" if row["links_bytes"] else "—"
            lines.append(f"| {label(name)} | " + " | ".join(cells) + f" | {build} | {links} |")
        lines.append("")
        lines.append(floor_note)
        lines.append(
            "Default row: QPS. Recall at each ef (identical for every variant): "
            + ", ".join(f"ef {ef}: {base_pts[ef]['recall_at_k']:.4f}" for ef in efs)
            + "."
        )
        # Work per query: the same for every variant (identical searches), shown once, with
        # FAISS's own counters at the same build when the session has it.
        rows = [("vindex", base)] + [
            ("faiss", f)
            for f in faiss
            if (f["config"]["M"], f["config"]["ef_construction"]) == (m, efc)
        ]
        if any(p.get("search_stats") for _, r in rows for p in r["points"]):
            lines += [
                "",
                (
                    "Mean work per query (untimed counting pass). Same definitions as FAISS "
                    "1.16.1's hnsw_stats (greedy-sweep and newly visited layer-0 distances; one "
                    "hop per neighbour-list scan), except that vindex also counts the entry-point "
                    "distance (+1 per query). FAISS does not count visited nodes:"
                ),
                "",
                "| Library | ef | Recall | Distances | Visited | Hops |",
                "|---|---|---|---|---|---|",
            ]
            for lib, r in rows:
                for p in r["points"]:
                    st = p.get("search_stats")
                    if not st:
                        continue
                    visited = "—" if st.get("visited") is None else f"{st['visited']:,.1f}"
                    lines.append(
                        f"| {lib} | {p['params']['ef_search']} | {p['recall_at_k']:.4f} | "
                        f"{st['distance_computations']:,.1f} | {visited} | {st['hops']:,.1f} |"
                    )
    return "\n".join(lines) + "\n", data


def main(argv: list[str] | None = None) -> int:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawTextHelpFormatter)
    p.add_argument("session", type=Path)
    p.add_argument("--target", type=float, default=TARGET)
    p.add_argument("--plots", type=Path, default=None, help="write PNGs here (e.g. ../docs/img)")
    p.add_argument("--ablation", action="store_true", help="M4: compare vindex variants")
    p.add_argument("--noise-floor", type=float, default=NOISE_FLOOR,
                   help="ablation: smallest gap that can count as a difference")  # fmt: skip
    a = p.parse_args(argv)
    try:
        session = json.loads(a.session.read_text())
        schema.validate(session)
    except (OSError, json.JSONDecodeError, schema.SchemaError) as e:
        print(f"analyze.py: {a.session}: {e}", file=sys.stderr)
        return 2
    if session.get("kind") != "session":
        print("analyze.py: expected a sweep session file (kind: session)", file=sys.stderr)
        return 2
    session["_source"] = str(a.session)
    if a.ablation:
        try:
            text, _ = ablation(session, a.noise_floor)
        except AblationError as e:
            print(f"analyze.py: {e}", file=sys.stderr)
            return 2
        print(text)
        return 0
    text, _ = report(session, a.target)
    print(text)
    if a.plots:
        for path in plot(session, a.plots, a.target):
            print(f"wrote {path}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
