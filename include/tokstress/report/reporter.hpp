#pragma once

#include <cstdint>
#include <span>

#include "tokstress/config.hpp"
#include "tokstress/stats/record.hpp"
#include "tokstress/stats/summary.hpp"

namespace tokstress::report {

/// A snapshot of `LiveCounters`, summed across workers, for the progress line.
struct ProgressSnapshot {
    std::uint64_t started = 0;
    std::uint64_t completed = 0;
    std::uint64_t errors = 0;
    std::uint64_t output_tokens = 0;
    double elapsed_s = 0.0;  ///< since t0, warm-up included
    double total_s = 0.0;    ///< planned run length: warm-up + duration (drain excluded)
    /// Set once `elapsed_s` passes `total_s` while requests are still in flight: the run is in
    /// its drain phase, which ends when they finish or `drain_timeout_s` expires.
    bool draining = false;
    double drain_elapsed_s = 0.0;
    double drain_timeout_s = 0.0;
};

/// Extension point: where results go. All default methods are no-ops, so a reporter only
/// implements what it cares about.
class Reporter {
public:
    Reporter() = default;
    virtual ~Reporter() = default;
    virtual void on_run_start(const RunConfig& /*config*/) {}
    virtual void on_progress(const ProgressSnapshot& /*snapshot*/) {}
    virtual void on_finish(const stats::RunSummary& /*summary*/,
                           std::span<const stats::RequestRecord> /*records*/) {}

protected:
    // Not through the interface (that would slice), only by a derived class (C.67).
    Reporter(const Reporter&) = default;
    Reporter& operator=(const Reporter&) = default;
    Reporter(Reporter&&) = default;
    Reporter& operator=(Reporter&&) = default;
};

}  // namespace tokstress::report
