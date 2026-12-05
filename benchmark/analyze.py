#!/usr/bin/env python3
"""Turn raw Google Benchmark JSON into benchmark/results/overhead.md.

End-to-end rows (those with the counter "ttft_overhead_ms_p50") are judged against the accuracy
criterion; all other rows with counters "n" and "threads" are listed as micro-benchmark times.
With repetitions, values are medians and the spread is min-max (or +/- standard deviation if only
aggregates were recorded).
"""

from __future__ import annotations

import argparse
import json
import statistics
from collections import defaultdict
from pathlib import Path

UNIT_TO_MS = {"ns": 1e-6, "us": 1e-3, "ms": 1.0, "s": 1e3}
MAX_OVERHEAD_MS = 1.0
MAX_MOCK_DELAY_MS = 0.2
# The accuracy-criterion loads (benchmark/README.md) and their req/s limit; others are trends.
CRITERION = {("BM_E2eOverhead", 100): None, ("BM_E2eOverheadPaced", 2000): 3000.0}

Key = tuple[str, int, int]


class Group:
    """All repetitions of one (benchmark, n, threads) combination."""

    def __init__(self) -> None:
        self.runs: list[dict] = []
        self.aggregates: dict[str, dict] = {}
        self.failed = 0

    def value(self, field: str) -> float:
        if self.runs:
            return statistics.median(r[field] for r in self.runs)
        return self.aggregates["median"][field]

    def spread(self, field: str) -> str:
        if len(self.runs) > 1:
            values = [r[field] for r in self.runs]
            return f" [{min(values):.3f}, {max(values):.3f}]"
        if not self.runs and "stddev" in self.aggregates:
            return f" +/- {self.aggregates['stddev'][field]:.3f}"
        return ""

    def total_errors(self) -> float:
        # A single failing repetition makes the result invalid, so never hide it in a median.
        if self.runs:
            return max(r["errors"] for r in self.runs)
        mean = self.aggregates.get("mean", self.aggregates["median"])
        return max(mean["errors"], self.aggregates["median"]["errors"])

    @property
    def is_e2e(self) -> bool:
        row = self.runs[0] if self.runs else self.aggregates["median"]
        return "ttft_overhead_ms_p50" in row


def load(path: Path) -> dict[Key, Group]:
    groups: dict[Key, Group] = defaultdict(Group)
    keys: dict[
        str, Key
    ] = {}  # stddev rows carry stddev(n) == 0, so key by run_name instead
    rows = json.loads(path.read_text())["benchmarks"]
    for row in rows:
        if "threads" not in row or "n" not in row:
            continue
        if row.get("aggregate_name") in (None, "median"):
            name = row.get("run_name", row["name"])
            keys[name] = (name.split("/")[0], int(row["n"]), int(row["threads"]))
    for row in rows:
        name = row.get("run_name", row["name"])
        if row.get("error_occurred"):
            parts = name.split("/")
            groups[keys.get(name, (parts[0], int(parts[1]), int(parts[2])))].failed += 1
            continue
        key = keys.get(name)
        if key is None:
            continue
        row = {
            **row,
            "time_ms": row["real_time"] * UNIT_TO_MS[row.get("time_unit", "ns")],
        }
        if row.get("run_type") == "aggregate":
            groups[key].aggregates[row["aggregate_name"]] = row
        else:
            groups[key].runs.append(row)
    return dict(groups)


def verdict(key: Key, group: Group) -> str:
    name, n, _ = key
    if (name, n) not in CRITERION:
        return "trend"
    if group.failed:
        return "invalid (failed runs)"
    limit = CRITERION[(name, n)]
    if group.value("mock_send_delay_ms_p50") > MAX_MOCK_DELAY_MS:
        return "invalid (mock late)"
    if group.total_errors() > 0:
        return "invalid (errors)"
    if limit is not None and group.value("req_per_s") > limit:
        return "invalid (rate above limit)"
    overheads = (
        group.value("ttft_overhead_ms_p50"),
        group.value("tpot_overhead_ms_p50"),
    )
    return "met" if max(map(abs, overheads)) <= MAX_OVERHEAD_MS else "missed"


def render(groups: dict[Key, Group]) -> str:
    lines = ["# Benchmark results", ""]
    measured = {
        k: g for k, g in sorted(groups.items()) if g.runs or "median" in g.aggregates
    }
    e2e = {k: g for k, g in measured.items() if g.is_e2e}
    micro = {k: g for k, g in measured.items() if not g.is_e2e}
    if e2e:
        reps = max(len(g.runs) for g in e2e.values())
        lines += [
            "## End-to-end overhead",
            "",
            "Measured minus configured TTFT/TPOT (p50, ms) against the in-process mock. *Mock delay* "
            "is how late the mock itself sent first tokens (p50, ms).",
            f"Criterion: both overheads within {MAX_OVERHEAD_MS:g} ms; a run is valid only with a mock "
            f"delay of at most {MAX_MOCK_DELAY_MS:g} ms and no errors.",
            "",
        ]
        if reps > 1:
            lines += [
                f"Median [min, max] of {reps} repetitions; errors are the worst one.",
                "",
            ]
        lines += [
            "| load | streams | workers | TTFT overhead | TPOT overhead | mock delay | req/s "
            "| errors | criterion |",
            "|---|---:|---:|---:|---:|---:|---:|---:|---|",
        ]
        for key, g in e2e.items():
            name, n, threads = key
            cells = [
                f"{g.value(f):.3f}{g.spread(f)}"
                for f in (
                    "ttft_overhead_ms_p50",
                    "tpot_overhead_ms_p50",
                    "mock_send_delay_ms_p50",
                )
            ]
            lines.append(
                f"| {name} | {n:,} | {threads} | {' | '.join(cells)} | {g.value('req_per_s'):,.0f} "
                f"| {g.total_errors():.0f} | {verdict(key, g)} |"
            )
        lines.append("")
    failed = {k: g for k, g in sorted(groups.items()) if g.failed}
    if failed:
        lines += ["**Failed runs** (not in the tables):", ""]
        lines += [
            f"- {n} (n = {size:,}, {t} threads): {g.failed}"
            for (n, size, t), g in failed.items()
        ]
        lines.append("")
    if micro:
        lines += [
            "## Micro-benchmarks",
            "",
            "Every thread processes the full n: equal times across threads mean perfect scaling.",
            "",
            "| benchmark | n | threads | time [ms] |",
            "|---|---:|---:|---:|",
        ]
        for (name, n, threads), g in micro.items():
            lines.append(f"| {name} | {n:,} | {threads} | {g.value('time_ms'):.3f} |")
        lines.append("")
    return "\n".join(lines)


def main() -> None:
    ap = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    ap.add_argument("raw", type=Path, help="raw Google Benchmark JSON")
    ap.add_argument("--out", type=Path, default=Path("benchmark/results"))
    a = ap.parse_args()

    groups = load(a.raw)
    if not groups:
        raise SystemExit("No benchmark rows with n/threads counters found.")
    a.out.mkdir(parents=True, exist_ok=True)
    (a.out / "overhead.md").write_text(render(groups))
    print(f"wrote {a.out / 'overhead.md'}")


if __name__ == "__main__":
    main()
