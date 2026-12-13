#pragma once

#include <string>
#include <vector>

#include "tokstress/report/platform.hpp"
#include "tokstress/report/reporter.hpp"

namespace tokstress::report {

/// A warning or note under the summary table: the run's numbers need reading with it.
struct SummaryNotice {
    enum class Level { Warning, Note };
    Level level = Level::Note;
    std::string text;  ///< without the "WARNING: " or "note: " the table prints before it
};

/// The warnings and notes `format_summary` ends with, in order, for the HTML report to show the
/// same. Pure.
[[nodiscard]] std::vector<SummaryNotice> summary_notices(const stats::RunSummary& summary,
                                                         Platform platform = kPlatform);

/// The full summary block printed by `StdoutTableReporter`. Pure, so it is unit-testable.
/// `platform` decides the advice for late sends (see `suggest_precise_timers`).
[[nodiscard]] std::string format_summary(const stats::RunSummary& summary,
                                         Platform platform = kPlatform);

/// Prints the summary table to stdout: TTFT/TPOT/ITL/E2E percentiles, req/s, tok/s, error rate
/// and goodput - the acceptance-criterion output format.
class StdoutTableReporter final : public Reporter {
public:
    void on_finish(const stats::RunSummary& summary,
                   std::span<const stats::RequestRecord> records) override;
};

}  // namespace tokstress::report
