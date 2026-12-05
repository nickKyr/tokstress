"""Charts for the tokstress vLLM/Kaggle-T4 run. Usage: python3 plot.py <results_dir> <out_dir>"""

import json
import statistics as st
import sys
from pathlib import Path

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt

RES, OUT = Path(sys.argv[1]), Path(sys.argv[2])
OUT.mkdir(parents=True, exist_ok=True)

BLUE, ORANGE, AQUA = "#257de0", "#f47230", "#00b894"
TEXT, TEXT2, GRID = "#191919", "#666666", "#e6e6e6"
SUBTITLE = "vLLM 0.34.0 · Qwen2.5-1.5B-Instruct (fp16) · 1× Tesla T4 (Kaggle) · 256 in / 128 out tokens · tokstress 0.1.0"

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
        "grid.color": GRID,
        "grid.linewidth": 0.8,
        "lines.linewidth": 2,
        "lines.solid_capstyle": "round",
        "lines.solid_joinstyle": "round",
    }
)


def summary(name):
    return json.load(open(RES / name / "summary.json"))


def raw(name):
    with open(RES / name / "raw.jsonl") as f:
        rows = [json.loads(line) for line in f]
    return sorted((r for r in rows if not r.get("warmup")), key=lambda r: r["seq"])


def finish(fig, ax, title, fname):
    ax.set_title(title, loc="left", fontsize=11, color=TEXT, pad=24, fontweight="bold")
    ax.text(0, 1.02, SUBTITLE, transform=ax.transAxes, fontsize=8, color=TEXT2)
    fig.tight_layout()
    for ext in ("png", "svg"):
        fig.savefig(OUT / f"{fname}.{ext}", dpi=200, facecolor="white")
    plt.close(fig)


CLOSED = [1, 4, 16, 32, 64, 128]
RATES = [2, 4, 6, 8, 10]
closed = {c: summary(f"c{c}") for c in CLOSED}
pois = {r: summary(f"poisson{r}") for r in RATES}

# 1. throughput vs concurrency (closed loop)
fig, ax = plt.subplots(figsize=(8, 4.6))
y = [closed[c]["output_tokens_per_s"] for c in CLOSED]
ax.plot(
    CLOSED,
    y,
    color=BLUE,
    marker="o",
    markersize=6,
    markeredgecolor="white",
    markeredgewidth=2,
)
ax.set_xscale("log", base=2)
ax.set_xticks(CLOSED, [str(c) for c in CLOSED])
ax.set_xlabel("Concurrent requests (closed loop)")
ax.set_ylabel("Output tokens/s")
ax.set_ylim(0, 1400)
for c, v in zip(CLOSED, y):
    ax.annotate(
        f"{v:,.0f}",
        (c, v),
        textcoords="offset points",
        xytext=(0, 9),
        ha="center",
        fontsize=9,
        color=TEXT,
    )
finish(
    fig,
    ax,
    "Throughput: ~13× from 1 to 16 users, only ~2× more from 16 to 128",
    "throughput_vs_concurrency",
)

# 2. latency vs throughput: per-user TPOT (p50) against total throughput, closed vs open loop
fig, ax = plt.subplots(figsize=(8, 4.8))
cx = [closed[c]["output_tokens_per_s"] for c in CLOSED]
cy = [closed[c]["tpot"]["p50_ms"] for c in CLOSED]
px = [pois[r]["output_tokens_per_s"] for r in RATES]
py = [pois[r]["tpot"]["p50_ms"] for r in RATES]
ax.plot(
    cx,
    cy,
    color=BLUE,
    marker="o",
    markersize=6,
    markeredgecolor="white",
    markeredgewidth=2,
    label="Closed loop (N users)",
)
ax.plot(
    px,
    py,
    color=ORANGE,
    marker="s",
    markersize=6,
    markeredgecolor="white",
    markeredgewidth=2,
    label="Open loop (Poisson rate)",
)
for c, x_, y_ in zip(CLOSED, cx, cy):
    ax.annotate(
        f"{c} user" + ("s" if c > 1 else ""),
        (x_, y_),
        textcoords="offset points",
        xytext=(6, -13),
        ha="left",
        fontsize=8.5,
        color=TEXT,
    )
for r, x_, y_ in zip(RATES, px, py):
    ax.annotate(
        f"{r}/s",
        (x_, y_),
        textcoords="offset points",
        xytext=(-6, 7),
        ha="right",
        fontsize=8.5,
        color=TEXT,
    )
ax.set_xlabel("Total output tokens/s")
ax.set_ylabel("Time per output token, p50 (ms)")
ax.set_ylim(0, 175)
ax.set_xlim(0, 1450)
ax.legend(frameon=False, loc="upper left", fontsize=9, labelcolor=TEXT)
finish(fig, ax, "Every extra token/s costs each user speed", "latency_vs_throughput")

# 3. TTFT: closed vs open loop at similar request rates
fig, ax = plt.subplots(figsize=(8, 4.8))
crx = [closed[c]["successful_requests_per_s"] for c in CLOSED]
cry = [closed[c]["ttft"]["p50_ms"] for c in CLOSED]
prx = [pois[r]["successful_requests_per_s"] for r in RATES]
pry = [pois[r]["ttft"]["p50_ms"] for r in RATES]
ax.plot(
    crx,
    cry,
    color=BLUE,
    marker="o",
    markersize=6,
    markeredgecolor="white",
    markeredgewidth=2,
    label="Closed loop (N users, fixed 128-token outputs)",
)
ax.plot(
    prx,
    pry,
    color=ORANGE,
    marker="s",
    markersize=6,
    markeredgecolor="white",
    markeredgewidth=2,
    label="Open loop (Poisson arrivals)",
)
for c, x_, y_ in zip(CLOSED, crx, cry):
    ax.annotate(
        f"{c}",
        (x_, y_),
        textcoords="offset points",
        xytext=(-7, 6),
        ha="right",
        fontsize=8.5,
        color=TEXT,
    )
for r, x_, y_ in zip(RATES, prx, pry):
    ax.annotate(
        f"{r}/s",
        (x_, y_),
        textcoords="offset points",
        xytext=(7, -12),
        ha="left",
        fontsize=8.5,
        color=TEXT,
    )
ax.set_xlabel("Completed requests/s")
ax.set_ylabel("Time to first token, p50 (ms)")
ax.set_ylim(0, 1400)
ax.legend(frameon=False, loc="upper left", fontsize=9, labelcolor=TEXT)
finish(fig, ax, "Same request rate, very different TTFT", "ttft_closed_vs_open")

# 4. Poisson: TTFT over the run (rolling median), shows the server starting to fall behind at 10/s
fig, ax = plt.subplots(figsize=(8, 4.6))
for r, col, mk in [(6, AQUA, "^"), (8, BLUE, "o"), (10, ORANGE, "s")]:
    rows = raw(f"poisson{r}")
    t = [
        i / r for i in range(len(rows))
    ]  # approx. planned send time: arrivals are ~1/rate apart
    v = [row["ttft_ms"] for row in rows]
    w = max(5, r * 5)  # ~5 s rolling window
    med = [st.median(v[max(0, i - w + 1) : i + 1]) for i in range(len(v))]
    ax.plot(t, med, color=col, linewidth=2)
    ax.annotate(
        f"{r} req/s",
        (t[-1], med[-1]),
        textcoords="offset points",
        xytext=(6, 0),
        va="center",
        fontsize=9,
        color=TEXT,
    )
ax.set_xlabel("Time into the run (s, approx.)")
ax.set_ylabel("Time to first token, rolling median (ms)")
ax.set_xlim(0, 70)
ax.set_ylim(0, None)
finish(
    fig,
    ax,
    "At 10 req/s TTFT drifts up to ~500 ms; at 6–8 req/s it stays flat",
    "poisson_ttft_over_time",
)

print("charts written to", OUT)
