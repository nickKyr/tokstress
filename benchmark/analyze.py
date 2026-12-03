#!/usr/bin/env python3
"""Turn raw benchmark results into speedup / efficiency tables and a plot.

Reads either
  * Google Benchmark JSON (C++): each benchmark sets counters "n" and "threads", or
  * a JSON list of {"name", "n", "workers", "seconds"} records (Python harness).

For every (benchmark, n) group:
  speedup     S(p) = T(1) / T(p)
  efficiency  E(p) = S(p) / p
Writes <out>/speedup.md and, if matplotlib is installed, <out>/speedup.png.
"""

from __future__ import annotations

import argparse
import json
from collections import defaultdict
from pathlib import Path

UNIT_TO_SECONDS = {"ns": 1e-9, "us": 1e-6, "ms": 1e-3, "s": 1.0}


def load(path: Path) -> list[dict[str, float | str]]:
    data = json.loads(path.read_text())
    if isinstance(data, list):  # Python harness
        return [
            {
                "name": r["name"],
                "n": int(r["n"]),
                "workers": int(r["workers"]),
                "seconds": float(r["seconds"]),
            }
            for r in data
        ]

    # Google Benchmark: use the median aggregate when repetitions were run
    rows = data["benchmarks"]
    has_aggregates = any(r.get("run_type") == "aggregate" for r in rows)
    out = []
    for r in rows:
        if has_aggregates and r.get("aggregate_name") != "median":
            continue
        if "threads" not in r or "n" not in r:
            continue  # benchmark does not follow the n/threads convention
        out.append(
            {
                "name": r.get("run_name", r["name"]).split("/")[0],
                "n": int(r["n"]),
                "workers": int(r["threads"]),
                "seconds": float(r["real_time"])
                * UNIT_TO_SECONDS[r.get("time_unit", "ns")],
            }
        )
    return out


def analyze(
    records: list[dict[str, float | str]],
) -> dict[tuple[str, int], list[dict[str, float]]]:
    groups: dict[tuple[str, int], list[dict[str, float | str]]] = defaultdict(list)
    for r in records:
        groups[(str(r["name"]), int(r["n"]))].append(r)

    result = {}
    for key, rows in sorted(groups.items()):
        rows = sorted(rows, key=lambda r: int(r["workers"]))
        base = next((r for r in rows if int(r["workers"]) == 1), rows[0])
        t1 = float(base["seconds"]) * int(
            base["workers"]
        )  # if no p=1 run, assume linear
        result[key] = [
            {
                "workers": int(r["workers"]),
                "seconds": float(r["seconds"]),
                "speedup": t1 / float(r["seconds"]),
                "efficiency": t1 / float(r["seconds"]) / int(r["workers"]),
            }
            for r in rows
        ]
    return result


def write_markdown(
    result: dict[tuple[str, int], list[dict[str, float]]], path: Path
) -> None:
    lines = [
        "# Benchmark results",
        "",
        "Speedup S(p) = T(1)/T(p); efficiency E(p) = S(p)/p.",
        "",
    ]
    for (name, n), rows in result.items():
        lines += [
            f"## {name} (n = {n:,})",
            "",
            "| workers | time [ms] | speedup | efficiency |",
            "|--------:|----------:|--------:|-----------:|",
        ]
        for r in rows:
            lines.append(
                f"| {r['workers']:d} | {r['seconds'] * 1e3:.3f} | "
                f"{r['speedup']:.2f}x | {r['efficiency']:.0%} |"
            )
        lines.append("")
    path.write_text("\n".join(lines))


def write_plot(
    result: dict[tuple[str, int], list[dict[str, float]]], path: Path
) -> bool:
    try:
        import matplotlib

        matplotlib.use("Agg")
        import matplotlib.pyplot as plt
    except ImportError:
        return False

    fig, (ax_s, ax_e) = plt.subplots(1, 2, figsize=(11, 4))
    max_p = 1
    for (name, n), rows in result.items():
        p = [r["workers"] for r in rows]
        max_p = max(max_p, *p)
        label = f"{name} (n={n:,})"
        ax_s.plot(p, [r["speedup"] for r in rows], marker="o", label=label)
        ax_e.plot(p, [r["efficiency"] for r in rows], marker="o", label=label)
    ax_s.plot([1, max_p], [1, max_p], "k:", lw=1, label="ideal")
    ax_e.axhline(1.0, color="k", ls=":", lw=1)
    ax_s.set(xlabel="workers p", ylabel="speedup S(p)", title="Speedup")
    ax_e.set(
        xlabel="workers p", ylabel="efficiency E(p)", title="Efficiency", ylim=(0, 1.1)
    )
    for ax in (ax_s, ax_e):
        ax.set_xscale("log", base=2)
        ax.grid(alpha=0.3)
    ax_s.legend(fontsize=8)
    fig.tight_layout()
    fig.savefig(path, dpi=150)
    return True


def main() -> None:
    ap = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    ap.add_argument("raw", type=Path, help="raw benchmark JSON")
    ap.add_argument("--out", type=Path, default=Path("benchmark/results"))
    a = ap.parse_args()

    result = analyze(load(a.raw))
    if not result:
        raise SystemExit("No benchmark rows with n/workers information found.")
    a.out.mkdir(parents=True, exist_ok=True)
    write_markdown(result, a.out / "speedup.md")
    plotted = write_plot(result, a.out / "speedup.png")
    print(
        f"wrote {a.out / 'speedup.md'}"
        + (f" and {a.out / 'speedup.png'}" if plotted else "")
    )


if __name__ == "__main__":
    main()
