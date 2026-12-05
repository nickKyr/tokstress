#pragma once

#include <string>

#include "tokstress/report/reporter.hpp"

namespace tokstress::report {

/// Writes `<output_dir>/summary.json` - the full `RunSummary`, documented in the README
/// (docs/design.md 2.8, acceptance criteria).
class JsonSummaryReporter final : public Reporter {
public:
    void on_run_start(const RunConfig& config) override {
        output_dir_ = config.output_dir;
        extra_body_ = config.extra_body;
    }
    void on_finish(const stats::RunSummary& summary,
                   std::span<const stats::RequestRecord> records) override;

private:
    std::string output_dir_;
    std::string extra_body_;  ///< `RunConfig::extra_body`, written back as an object
};

}  // namespace tokstress::report
