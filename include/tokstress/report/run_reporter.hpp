#pragma once

#include "tokstress/report/multi_reporter.hpp"

namespace tokstress::report {

/// The reporters of one run: the progress line, summary.json, raw.jsonl and report.csv, and the
/// summary table on stdout if `summary_table` is set. A single run prints the table; a sweep step
/// does not (the sweep prints one line per step and its own table).
[[nodiscard]] MultiReporter make_run_reporter(bool summary_table);

}  // namespace tokstress::report
