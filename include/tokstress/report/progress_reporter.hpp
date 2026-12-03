#pragma once

#include <string>

#include "tokstress/report/reporter.hpp"

namespace tokstress::report {

/// The progress line, without the leading carriage return. `[elapsed / warm-up+duration]`, with
/// `drain <t> / <timeout>` appended only while draining (elapsed is then capped at the planned
/// length so the main counter never reads past 100%). Pure, so it is unit-testable.
[[nodiscard]] std::string format_progress_line(const ProgressSnapshot& snapshot);

/// Live single-line terminal progress at whatever cadence the engine calls `on_progress` (the
/// engine ticks it at ~10 Hz). Auto-disabled when stdout is not a TTY or `--no-progress` was
/// given, so piped/CI output stays clean (docs/design.md 2.8).
class ProgressReporter final : public Reporter {
public:
    void on_run_start(const RunConfig& config) override;
    void on_progress(const ProgressSnapshot& snapshot) override;
    void on_finish(const stats::RunSummary& summary,
                   std::span<const stats::RequestRecord> records) override;

private:
    bool enabled_ = false;
};

}  // namespace tokstress::report
