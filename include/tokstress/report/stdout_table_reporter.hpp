#pragma once

#include <string>

#include "tokstress/report/platform.hpp"
#include "tokstress/report/reporter.hpp"

namespace tokstress::report {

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
