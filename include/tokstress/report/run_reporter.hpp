#pragma once

#include <optional>

#include "tokstress/report/multi_reporter.hpp"
#include "tokstress/report/report_data.hpp"

namespace tokstress::report {

/// The reporters of one run: the progress line, summary.json, raw.jsonl and report.csv, the
/// summary table on stdout if `summary_table` is set, and last report.html (`HtmlReporter`). A
/// single run prints the table; a sweep step does not (the sweep prints one line per step and its
/// own table), and passes `sweep_step` for its page's link back to the sweep's.
[[nodiscard]] MultiReporter make_run_reporter(bool summary_table,
                                              std::optional<SweepStepLink> sweep_step = {});

}  // namespace tokstress::report
