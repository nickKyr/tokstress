#pragma once

#include <filesystem>
#include <iosfwd>
#include <nlohmann/json.hpp>

#include "tokstress/report/report_data.hpp"
#include "tokstress/stats/summary.hpp"

// `tokstress report <results-dir>` (docs/design.md 10.11): builds report.html again from the files
// a run or a sweep wrote, for older results too.

namespace tokstress::report {

/// Runs the subcommand: `argv[0]` is "report". Writes `report: <path>` for each page to `out` and
/// errors to `err`. Returns 0 (written), 1 (cannot read or write; nothing is written then) or 2
/// (usage).
[[nodiscard]] int report_command(int argc, const char* const* argv, std::ostream& out,
                                 std::ostream& err);

/// A run's `RunSummary` from its summary.json, as far as the report needs it: the inverse of what
/// `JsonSummaryReporter` writes. Older layouts (schema 1-6) read as well; fields they lack stay
/// empty. Throws `std::runtime_error` for a newer schema or malformed content.
[[nodiscard]] stats::RunSummary summary_from_json(const nlohmann::json& doc);

/// A visitor over the requests in a run's raw.jsonl, read line by line on each call.
[[nodiscard]] RecordVisitor visit_raw_jsonl(const std::filesystem::path& path);

}  // namespace tokstress::report
