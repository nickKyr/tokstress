#pragma once

#include <string>

#include "tokstress/report/reporter.hpp"

namespace tokstress::report {

/// Writes `<output_dir>/raw.jsonl`: one JSON object per request, including warm-up and
/// truncated rows (flagged, not omitted) so the file is a complete record of the run
/// (docs/design.md 2.8, acceptance criteria).
class JsonlRawReporter final : public Reporter {
public:
    void on_run_start(const RunConfig& config) override { output_dir_ = config.output_dir; }
    void on_finish(const stats::RunSummary& summary,
                   std::span<const stats::RequestRecord> records) override;

private:
    std::string output_dir_;
};

}  // namespace tokstress::report
