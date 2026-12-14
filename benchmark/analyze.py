#!/usr/bin/env python3
"""Turn raw Google Benchmark JSON into benchmark/results/overhead.md.

End-to-end rows (those with the counter "ttft_overhead_ms_p50") are judged against the accuracy
criterion, on the exact overheads ("*_overhead_ms_exact", the median over the requests) when the raw
file has them, else on the histogram p50 (older raw files); all other rows with counters "n" and "threads" are listed as micro-benchmark times.
With repetitions, values are medians and the spread is min-max (or +/- standard deviation if only
aggregates were recorded).

The file starts with where the numbers come from: tokstress version (CMakeLists.txt) and commit
(git), the machine's CPU, memory and OS, the date and the repetitions. Run it on the machine that
ran the benchmarks, in the checkout they were built from; otherwise pass --version and --commit.
A raw file with another core count than this machine gets "an unknown machine" (host names are no
help: macOS changes them with the network).
"""

from __future__ import annotations

import argparse
import json
import math
import platform
import re
import os
import statistics
import subprocess
from collections import defaultdict
from pathlib import Path

UNIT_TO_MS = {"ns": 1e-6, "us": 1e-3, "ms": 1.0, "s": 1e3}
MAX_OVERHEAD_MS = 1.0
MAX_MOCK_DELAY_MS = 0.2
# The accuracy-criterion loads (benchmark/README.md) and their req/s limit; others are trends.
CRITERION = {("BM_E2eOverhead", 100): None, ("BM_E2eOverheadPaced", 2000): 3000.0}

# The mock's configured TTFT per end-to-end benchmark (bench_e2e_overhead.cpp): it sets the
# resolution of the TTFT p50 the overhead is computed from.
CONFIGURED_TTFT_MS = {"BM_E2eOverhead": 50.0, "BM_E2eOverheadPaced": 500.0}
HISTOGRAM_SIGNIFICANT_FIGURES = 3  # tokstress/stats/histogram.hpp
REPO = Path(__file__).resolve().parents[1]
# What the benchmark binary is built from: a change here makes the commit "+ local changes".
BUILD_INPUTS = [
    "src",
    "include",
    "tools/mock_server",
    "benchmark/CMakeLists.txt",
    "benchmark/*.cpp",
    "CMakeLists.txt",
    "CMakePresets.json",
    "vcpkg.json",
]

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
        return "ttft_overhead_ms_p50" in self._row

    @property
    def has_exact(self) -> bool:
        return "ttft_overhead_ms_exact" in self._row

    @property
    def _row(self) -> dict:
        return self.runs[0] if self.runs else self.aggregates["median"]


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


def histogram_step_ms(value_ms: float) -> float:
    """Width of the HdrHistogram bucket holding `value_ms`: 2^(floor(log2 v) - k) ns, where
    2^(k+1) is the sub-bucket count for the significant figures (k = 10 for 3 figures)."""
    sub_bucket_count = 2 ** math.ceil(math.log2(2 * 10**HISTOGRAM_SIGNIFICANT_FIGURES))
    value_ns = value_ms * 1e6
    if value_ns < sub_bucket_count:
        return 1e-6
    return (
        2 ** (math.floor(math.log2(value_ns)) - int(math.log2(sub_bucket_count)) + 1)
        / 1e6
    )


def _run(*cmd: str) -> str | None:
    try:
        out = subprocess.run(
            cmd, capture_output=True, text=True, check=True, timeout=10
        )
    except (OSError, subprocess.SubprocessError):
        return None
    return out.stdout.strip() or None


def project_version() -> str | None:
    match = re.search(
        r"project\([^)]*VERSION\s+(\S+)", (REPO / "CMakeLists.txt").read_text()
    )
    return match.group(1) if match else None


def git_commit() -> str | None:
    commit = _run("git", "-C", str(REPO), "rev-parse", "--short", "HEAD")
    if commit is None:
        return None
    changed = _run("git", "-C", str(REPO), "status", "--porcelain", "--", *BUILD_INPUTS)
    return f"{commit} + local changes" if changed else commit


def cpu_model() -> str | None:
    if platform.system() == "Darwin":
        return _run("sysctl", "-n", "machdep.cpu.brand_string")
    try:
        for line in Path("/proc/cpuinfo").read_text().splitlines():
            if line.startswith("model name"):
                return line.split(":", 1)[1].strip()
    except OSError:
        pass
    return None


def memory_gb() -> int | None:
    if platform.system() == "Darwin":
        size = _run("sysctl", "-n", "hw.memsize")
        return round(int(size) / 2**30) if size else None
    try:
        for line in Path("/proc/meminfo").read_text().splitlines():
            if line.startswith("MemTotal:"):
                return round(int(line.split()[1]) / 2**20)
    except OSError:
        pass
    return None


def os_name() -> str:
    if platform.system() == "Darwin":
        return f"macOS {platform.mac_ver()[0]}"
    try:
        info = platform.freedesktop_os_release()
        return info.get("PRETTY_NAME", f"Linux {platform.release()}")
    except OSError:
        return f"{platform.system()} {platform.release()}"


def provenance(
    context: dict, rows: list[dict], version: str | None, commit: str | None
) -> str:
    """One sentence: what was measured, where, when and how often."""
    version = version or project_version() or "unknown version"
    commit = commit or git_commit() or "unknown commit"
    cores = context.get("num_cpus")
    if cores is not None and cores != os.cpu_count():
        machine = f"an unknown machine ({cores} cores; analyzed on another one)"
    else:
        details = [f"{cores} cores" if cores else None]
        gb = memory_gb()
        details.append(f"{gb} GB" if gb else None)
        details = [d for d in details if d]
        machine = (cpu_model() or "an unknown CPU") + (
            f" ({', '.join(details)})" if details else ""
        )
        machine += f", {os_name()}"
    date = str(context.get("date", "unknown date"))[:10]
    reps = max((int(r.get("repetitions", 1)) for r in rows), default=1)
    return (
        f"Measures tokstress {version} (commit {commit}) on {machine}, {date}, "
        f"{reps} repetition{'s' if reps != 1 else ''} per benchmark."
    )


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
    kind = "exact" if group.has_exact else "p50"
    overheads = (
        group.value(f"ttft_overhead_ms_{kind}"),
        group.value(f"tpot_overhead_ms_{kind}"),
    )
    return "met" if max(map(abs, overheads)) <= MAX_OVERHEAD_MS else "missed"


def render(groups: dict[Key, Group], note: str = "") -> str:
    lines = ["# Benchmark results", ""]
    if note:
        lines += [note, ""]
    measured = {
        k: g for k, g in sorted(groups.items()) if g.runs or "median" in g.aggregates
    }
    e2e = {k: g for k, g in measured.items() if g.is_e2e}
    micro = {k: g for k, g in measured.items() if not g.is_e2e}
    if e2e:
        reps = max(len(g.runs) for g in e2e.values())
        exact = all(g.has_exact for g in e2e.values())
        if exact:
            intro = (
                "Measured minus configured TTFT/TPOT (ms) against the in-process mock: *exact* is the "
                "median over the requests, *histogram* the summary's p50 minus the configured value. "
                "*Mock delay* is how late the mock itself sent first tokens (p50, ms)."
            )
            judged = "both exact overheads"
        else:
            intro = (
                "Measured minus configured TTFT/TPOT (p50, ms) against the in-process mock. *Mock "
                "delay* is how late the mock itself sent first tokens (p50, ms)."
            )
            judged = "both overheads"
        lines += [
            "## End-to-end overhead",
            "",
            intro,
            f"Criterion: {judged} within {MAX_OVERHEAD_MS:g} ms; a run is valid only with a mock "
            f"delay of at most {MAX_MOCK_DELAY_MS:g} ms and no errors.",
            "",
        ]
        if reps > 1:
            lines += [
                f"Median [min, max] of {reps} repetitions; errors are the worst one.",
                "",
            ]
        steps = {
            name: histogram_step_ms(CONFIGURED_TTFT_MS[name])
            for name in sorted({k[0] for k in e2e})
            if name in CONFIGURED_TTFT_MS
        }
        if steps:
            listed = ", ".join(
                f"{step:.3f} ms at the {CONFIGURED_TTFT_MS[name]:g} ms TTFT of {name}"
                for name, step in steps.items()
            )
            subject = "the histogram TTFT overhead" if exact else "the TTFT overhead"
            lines += [
                f"Resolution: TTFT p50 comes from a histogram with {HISTOGRAM_SIGNIFICANT_FIGURES} "
                f"significant figures, so {subject} moves in steps: {listed}. Values one "
                "step apart, such as 0.171 and 0.433 ms at 500 ms, are neighbouring steps of the "
                "same result, not a regression."
                + (" The exact columns have no such steps." if exact else ""),
                "",
            ]
        fields = [
            "ttft_overhead_ms_p50",
            "tpot_overhead_ms_p50",
            "mock_send_delay_ms_p50",
        ]
        header = (
            "| load | streams | workers | TTFT overhead | TPOT overhead | mock delay "
        )
        align = "|---|---:|---:|---:|---:|---:|"
        if exact:
            fields = ["ttft_overhead_ms_exact", "tpot_overhead_ms_exact", *fields]
            header = (
                "| load | streams | workers | TTFT exact | TPOT exact | TTFT histogram "
                "| TPOT histogram | mock delay "
            )
            align = "|---|---:|---:|---:|---:|---:|---:|---:|"
        lines += [
            header + "| req/s | errors | criterion |",
            align + "---:|---:|---|",
        ]
        for key, g in e2e.items():
            name, n, threads = key
            cells = [f"{g.value(f):.3f}{g.spread(f)}" for f in fields]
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
    ap.add_argument(
        "--version", help="tokstress version measured (default: from CMakeLists.txt)"
    )
    ap.add_argument(
        "--commit",
        help="commit the benchmarks were built from (default: git, this checkout)",
    )
    a = ap.parse_args()

    groups = load(a.raw)
    if not groups:
        raise SystemExit("No benchmark rows with n/threads counters found.")
    raw = json.loads(a.raw.read_text())
    note = provenance(raw.get("context", {}), raw["benchmarks"], a.version, a.commit)
    a.out.mkdir(parents=True, exist_ok=True)
    (a.out / "overhead.md").write_text(render(groups, note))
    print(f"wrote {a.out / 'overhead.md'}")


if __name__ == "__main__":
    main()
