"""Charts of the hosted-API example: TTFT against prompt length, and the prompt cache's effect.

Usage: python3 tools/plot_hosted.py <results_dir> <out_dir>

<results_dir> holds the runs' --output-dir folders, read from their raw.jsonl:
  hosted-input-mixed          one run, random prompt lengths (--input-dist uniform)
  hosted-input-<n>            optional: separate runs at one length each, drawn as their medians;
                              runs from before the length-bounds fix, whose prompts were capped at --input-max
                              (its config.toml has input-max below input-mean) are skipped
  hosted-prefix8k-unique      a long shared-prefix workload, every prefix different (no reuse)
  hosted-prefix8k-shared      the same, one prefix for all requests (the cache can reuse it)
Writes hosted_ttft_vs_prompt.{png,svg} and hosted_prefix_cache.{png,svg} to <out_dir>.
Needs matplotlib.

Lengths are the server's prompt token counts (`prompt_tokens`), not the requested ones. The line
is a Theil-Sen fit (the median of the pairwise slopes), so the few stalled requests do not pull it.
"""

import json
import statistics
import sys
import tomllib
from pathlib import Path

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt

BLUE, ORANGE = "#257de0", "#f47230"
TEXT, TEXT2, GRID = "#191919", "#666666", "#e6e6e6"
SUBJECT = "27B open-weights model, hosted OpenAI-compatible API, 2026-12-15"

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


def measured(run_dir):
    """The run's measured (not warm-up) requests that succeeded."""
    records = (json.loads(line) for line in (run_dir / "raw.jsonl").open())
    return [r for r in records if not r["warmup"] and r["error"] == "none"]


def theil_sen(xs, ys):
    """(intercept, slope) of the Theil-Sen line through the points."""
    slopes = sorted(
        (ys[j] - ys[i]) / (xs[j] - xs[i])
        for i in range(len(xs))
        for j in range(i + 1, len(xs))
        if xs[j] != xs[i]
    )
    slope = slopes[len(slopes) // 2]
    return statistics.median(y - slope * x for x, y in zip(xs, ys)), slope


def titled(ax, title, subtitle):
    ax.set_title(title, loc="left", fontsize=11, color=TEXT, pad=24, fontweight="bold")
    ax.text(0, 1.02, subtitle, transform=ax.transAxes, fontsize=8, color=TEXT2)


def save(fig, out_dir, name):
    fig.tight_layout()
    for ext in ("png", "svg"):
        fig.savefig(out_dir / f"{name}.{ext}", dpi=200, facecolor="white")
    plt.close(fig)


def ttft_vs_prompt(results, out_dir):
    mixed = measured(results / "hosted-input-mixed")
    xs = [r["prompt_tokens"] / 1000 for r in mixed]
    ys = [r["ttft_ms"] / 1000 for r in mixed]
    intercept, slope = theil_sen(xs, ys)

    fig, ax = plt.subplots(figsize=(8, 4.8))
    ax.scatter(
        xs,
        ys,
        s=36,
        color=BLUE,
        edgecolors="white",
        linewidths=1,
        zorder=3,
        label=f"one request ({len(mixed)}, random prompt lengths in one run)",
    )
    end = max(xs) * 1.03
    ax.plot(
        [0, end],
        [intercept, intercept + slope * end],
        color=TEXT2,
        linewidth=2,
        zorder=2,
    )
    ax.annotate(
        f"{intercept:.1f} s + {slope:.2f} s per 1,000 tokens",
        xy=(end, intercept + slope * end),
        xytext=(-4, 10),
        textcoords="offset points",
        ha="right",
        color=TEXT,
        fontsize=9,
    )

    separate = sorted(results.glob("hosted-input-[0-9]*"))
    points = []
    for run_dir in separate:
        config = tomllib.loads((run_dir / "config.toml").read_text())
        if config["input-max"] < config["input-mean"]:
            print(f"skipped {run_dir.name}: its prompts were capped at input-max")
            continue
        records = measured(run_dir)
        if records:
            points.append(
                (
                    statistics.median(r["prompt_tokens"] for r in records) / 1000,
                    statistics.median(r["ttft_ms"] for r in records) / 1000,
                )
            )
    if points:
        ax.scatter(
            [p[0] for p in points],
            [p[1] for p in points],
            s=64,
            marker="D",
            color=ORANGE,
            edgecolors="white",
            linewidths=1.5,
            zorder=4,
            label="median of a separate run at one length",
        )

    ax.set_xlim(0, end)
    ax.set_ylim(0, max(ys) * 1.08)
    ax.set_xlabel("prompt length (thousand tokens, the server's count)")
    ax.set_ylabel("time to first token (s)")
    ax.legend(frameon=False, loc="upper left", fontsize=9, labelcolor=TEXT)
    titled(
        ax,
        "The first token waits ~0.14 s for every 1,000 prompt tokens",
        f"{SUBJECT}; 0.2 requests/s, no prompt cache hits",
    )
    save(fig, out_dir, "hosted_ttft_vs_prompt")
    return intercept, slope


def prefix_cache(results, out_dir):
    runs = [
        ("hosted-prefix8k-unique", "every prefix different", BLUE, "without reuse"),
        ("hosted-prefix8k-shared", "one prefix shared by all", ORANGE, "with reuse"),
    ]
    cut = 5.0  # seconds: the few stalled requests (up to ~27 s) would squash the rest
    fig, ax = plt.subplots(figsize=(8, 4.6))
    notes, medians = [], []
    for name, label, color, short in runs:
        records = measured(results / name)
        ttft = sorted(r["ttft_ms"] / 1000 for r in records)
        cached = sum(r["cached_prompt_tokens"] or 0 for r in records)
        prompt = sum(r["prompt_tokens"] for r in records)
        share = [(i + 1) / len(ttft) * 100 for i in range(len(ttft))]
        shown = [(t, s) for t, s in zip(ttft, share) if t <= cut]
        ax.step(
            [t for t, _ in shown],
            [s for _, s in shown],
            where="post",
            color=color,
            label=f"{label}: {cached / prompt:.0%} of the prompt cached",
        )
        median = statistics.median(ttft)
        medians.append(median)
        ax.plot(
            [median],
            [50],
            marker="o",
            markersize=8,
            color=color,
            markeredgecolor="white",
            markeredgewidth=1.5,
            zorder=4,
        )
        left = color == ORANGE
        ax.annotate(
            f"median {median:.2f} s",
            xy=(median, 50),
            xytext=(-8 if left else 8, 0),
            textcoords="offset points",
            ha="right" if left else "left",
            va="center",
            fontsize=9,
            color=TEXT,
        )
        above = sum(t > cut for t in ttft)
        if above:
            notes.append(f"{above} of {len(ttft)} {short}")
    ax.set_xlim(1, cut)
    ax.set_ylim(0, 100)
    ax.set_xlabel("time to first token (s)")
    ax.set_ylabel("requests at or below it (%)")
    ax.legend(frameon=False, loc="upper left", fontsize=9, labelcolor=TEXT)
    if notes:
        ax.text(
            1,
            -0.17,
            f"Above {cut:.0f} s, not shown (stalls): " + ", ".join(notes) + ".",
            transform=ax.transAxes,
            ha="right",
            fontsize=8,
            color=TEXT2,
        )
    titled(
        ax,
        f"97% of the prompt cached, but the first token only "
        f"{medians[0] - medians[1]:.2f} s sooner",
        f"{SUBJECT}; ~7,000-token prompts, 150 requests per run",
    )
    save(fig, out_dir, "hosted_prefix_cache")


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    results, out_dir = Path(sys.argv[1]), Path(sys.argv[2])
    out_dir.mkdir(parents=True, exist_ok=True)
    intercept, slope = ttft_vs_prompt(results, out_dir)
    print(
        f"TTFT = {intercept:.3f} s + {slope:.4f} s per 1,000 tokens ({1 / slope * 1000:.0f} tok/s)"
    )
    prefix_cache(results, out_dir)


if __name__ == "__main__":
    main()
