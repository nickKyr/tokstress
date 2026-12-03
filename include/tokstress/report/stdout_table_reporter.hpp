#pragma once

#include <string>

#include "tokstress/report/reporter.hpp"

namespace tokstress::report {

/// The full summary block printed by `StdoutTableReporter`. Pure, so it is unit-testable.
[[nodiscard]] std::string format_summary(const stats::RunSummary& summary);

/// Prints the summary table to stdout: TTFT/TPOT/ITL/E2E percentiles, req/s, tok/s, error rate
/// and goodput - the acceptance-criterion output format (docs/design.md 2.8).
class StdoutTableReporter final : public Reporter {
public:
    void on_finish(const stats::RunSummary& summary,
                   std::span<const stats::RequestRecord> records) override;
};

}  // namespace tokstress::report
