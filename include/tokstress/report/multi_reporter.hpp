#pragma once

#include <memory>
#include <vector>

#include "tokstress/report/reporter.hpp"

namespace tokstress::report {

/// Composite so the engine holds exactly one `Reporter` regardless of how many outputs are
/// configured (docs/design.md 2.8).
class MultiReporter final : public Reporter {
public:
    void add(std::unique_ptr<Reporter> reporter) { reporters_.push_back(std::move(reporter)); }

    void on_run_start(const RunConfig& config) override {
        for (auto& r : reporters_) {
            r->on_run_start(config);
        }
    }
    void on_progress(const ProgressSnapshot& snapshot) override {
        for (auto& r : reporters_) {
            r->on_progress(snapshot);
        }
    }
    void on_finish(const stats::RunSummary& summary,
                   std::span<const stats::RequestRecord> records) override {
        for (auto& r : reporters_) {
            r->on_finish(summary, records);
        }
    }

private:
    std::vector<std::unique_ptr<Reporter>> reporters_;
};

}  // namespace tokstress::report
