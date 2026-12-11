"""Chart of a tokstress sweep (--sweep): throughput, TTFT and goodput per load level.

Usage: python3 tools/plot_sweep.py <sweep_dir> <out_file_without_extension> [subtitle]

<sweep_dir> is a sweep's --output-dir: its sweep.json gives the levels, the knee and each level's
summary, and its config.toml the SLO thresholds. Writes <out>.png and <out>.svg. Needs matplotlib.

One panel per measure on a shared level axis (never two y-scales on one panel): output tok/s,
TTFT p50/p99 with the --slo-ttft threshold, and, when the knee is judged by SLOs, goodput with
the --sweep-min-goodput threshold. The band between the knee and the next level is where the
real limit lies: a sweep measures only the listed levels.
"""

import json
import sys
import textwrap
import tomllib
from pathlib import Path

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt
from matplotlib.ticker import FixedLocator, NullLocator

BLUE, ORANGE = "#257de0", "#f47230"
TEXT, TEXT2, GRID, BAND = "#191919", "#666666", "#e6e6e6", "#f2f2f2"

plt.rcParams.update(
    {
        "font.family": "DejaVu Sans",
        "font.size": 10,
        "axes.edgecolor": GRID,
        "axes.labelcolor": TEXT2,
        "xtick.color": TEXT2,
        "ytick.color": TEXT2,
        "axes.spines.top": False,
        "axes.spines.right": False,
        "axes.grid": True,
        "axes.axisbelow": True,
        "grid.color": GRID,
        "grid.linewidth": 0.8,
        "lines.linewidth": 2,
        "lines.solid_capstyle": "round",
        "lines.solid_joinstyle": "round",
    }
)


def millis(text):
    """A tokstress duration ("500ms", "1s", "0.5s") in milliseconds; None for "" (unset)."""
    if not text:
        return None
    if text.endswith("ms"):
        return float(text[:-2])
    if text.endswith("s"):
        return float(text[:-1]) * 1000.0
    return float(text) * 1000.0


def load(sweep_dir):
    sweep = json.loads((sweep_dir / "sweep.json").read_text())
    config = tomllib.loads((sweep_dir / "config.toml").read_text())
    if not sweep["steps"]:
        sys.exit(f"{sweep_dir}: the sweep has no steps")
    return sweep, config


def shade_limit(ax, sweep):
    """The band between the knee and the next level, where the real limit lies."""
    if sweep["knee"] is None or sweep["next_level"] is None:
        return
    ax.axvspan(sweep["knee"]["level"], sweep["next_level"], color=BAND, zorder=0, lw=0)


def threshold(ax, y, label):
    ax.axhline(y, color=TEXT2, lw=1, ls=(0, (4, 3)), zorder=1)
    ax.annotate(
        label,
        (0.0, y),
        xycoords=("axes fraction", "data"),
        xytext=(4, 4),
        textcoords="offset points",
        color=TEXT2,
        fontsize=9,
    )


def label_end(ax, x, y, text, color_text=TEXT2):
    """A direct label just right of a line's last point, in a text color (never the series')."""
    ax.annotate(
        text,
        (x, y),
        xytext=(6, 0),
        textcoords="offset points",
        va="center",
        color=color_text,
    )


def mark_knee(ax, x, y):
    ax.plot([x], [y], "o", ms=10, mfc="none", mec=TEXT, mew=1.5, zorder=4)
    ax.annotate(
        "knee",
        (x, y),
        xytext=(-10, 10),
        textcoords="offset points",
        ha="right",
        color=TEXT,
    )


def plot(sweep, config, subtitle):
    steps = sweep["steps"]
    levels = [s["level"] for s in steps]
    summaries = [s["summary"] for s in steps]
    knee = sweep["knee"]["step"] - 1 if sweep["knee"] else None
    slo_basis = sweep["knee_basis"] == "slo"

    panels = ["tok/s", "ttft"] + (["goodput"] if slo_basis else [])
    fig, axes = plt.subplots(
        1, len(panels), figsize=(4.2 * len(panels), 3.9), sharex=True
    )
    name = sweep["level_name"]

    for ax, panel in zip(axes, panels, strict=True):
        shade_limit(ax, sweep)
        if panel == "tok/s":
            values = [s["output_tokens_per_s"] for s in summaries]
            ax.plot(levels, values, "o-", color=BLUE, ms=7, zorder=3)
            ax.set_title("Output tokens/s", loc="left", color=TEXT, fontsize=11)
            ax.set_ylim(bottom=0, top=max(values) * 1.18)
            if knee is not None:
                mark_knee(ax, levels[knee], values[knee])
            label_end(ax, levels[-1], values[-1], f"{values[-1]:.0f}")
        elif panel == "ttft":
            p50 = [s["ttft"]["p50_ms"] for s in summaries]
            p99 = [s["ttft"]["p99_ms"] for s in summaries]
            ax.plot(levels, p99, "o-", color=BLUE, ms=7, zorder=3)
            ax.plot(levels, p50, "o-", color=ORANGE, ms=7, zorder=3)
            label_end(ax, levels[-1], p99[-1], "p99")
            label_end(ax, levels[-1], p50[-1], "p50")
            ax.set_title(
                "Time to first token (ms)", loc="left", color=TEXT, fontsize=11
            )
            ax.set_ylim(bottom=0, top=max(p99) * 1.15)
            slo = millis(config.get("slo-ttft", ""))
            if slo is not None:
                threshold(ax, slo, f"SLO {slo:g} ms")
            if knee is not None:
                mark_knee(ax, levels[knee], p99[knee])
        else:
            values = [100.0 * (s["goodput"] or 0.0) for s in summaries]
            ax.plot(levels, values, "o-", color=BLUE, ms=7, zorder=3)
            ax.set_title(
                "Goodput (% meeting every SLO)", loc="left", color=TEXT, fontsize=11
            )
            ax.set_ylim(0, 112)
            threshold(
                ax,
                100.0 * sweep["min_goodput"],
                f"pass ≥ {100 * sweep['min_goodput']:g}%",
            )
            if knee is not None:
                mark_knee(ax, levels[knee], values[knee])

    for ax in axes:
        ax.set_xscale("log", base=2)
        ax.xaxis.set_major_locator(FixedLocator(levels))
        ax.xaxis.set_minor_locator(NullLocator())
        ax.set_xticklabels([f"{x:g}" for x in levels])
        ax.set_xlim(levels[0] / 1.35, levels[-1] * 1.6)
        ax.set_xlabel(name)
        ax.grid(axis="x", visible=False)

    if knee is not None:
        kind = "Knee" if slo_basis else "Throughput knee"
        headline = (
            f"{kind} at {name} {levels[knee]:g}: the limit is between "
            f"{levels[knee]:g} and {sweep['next_level']:g} (shaded)"
        )
    elif sweep["all_passed"]:
        headline = f"No knee found: every level passed (highest tested: {levels[-1]:g})"
    else:
        headline = f"No knee: stopped ({sweep['stop_reason']})"
    fig.suptitle(
        headline, x=0.01, ha="left", color=TEXT, fontsize=12, fontweight="bold"
    )
    # Wrapped to the figure's width: about 15 characters of 9-point text per inch.
    lines = (
        textwrap.wrap(subtitle, width=int(fig.get_figwidth() * 15)) if subtitle else []
    )
    if lines:
        fig.text(
            0.01, 0.905, "\n".join(lines), ha="left", va="top", color=TEXT2, fontsize=9
        )
    fig.tight_layout(rect=(0, 0, 1, 0.95 - 0.05 * len(lines)))
    return fig


def main():
    if len(sys.argv) not in (3, 4):
        sys.exit(__doc__)
    sweep_dir, out = Path(sys.argv[1]), Path(sys.argv[2])
    subtitle = sys.argv[3] if len(sys.argv) == 4 else ""
    sweep, config = load(sweep_dir)
    fig = plot(sweep, config, subtitle)
    out.parent.mkdir(parents=True, exist_ok=True)
    for ext in ("png", "svg"):
        fig.savefig(out.with_suffix(f".{ext}"), dpi=150, facecolor="white")
    print(f"wrote {out.with_suffix('.png')} and .svg")


if __name__ == "__main__":
    main()
