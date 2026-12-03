#pragma once

#include <string>

#include "tokstress/report/reporter.hpp"

namespace tokstress::report {

/// Writes `<output_dir>/report.csv`: the same per-request data as `raw.jsonl`, in CSV for
/// spreadsheets (docs/design.md 2.8, acceptance criteria).
class CsvReporter final : public Reporter {
public:
    void on_run_start(const RunConfig& config) override { output_dir_ = config.output_dir; }
    void on_finish(const stats::RunSummary& summary,
                   std::span<const stats::RequestRecord> records) override;

private:
    std::string output_dir_;
};

}  // namespace tokstress::report
