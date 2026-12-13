#pragma once

#include <span>

#include "tokstress/config.hpp"
#include "tokstress/stats/histogram.hpp"
#include "tokstress/stats/record.hpp"
#include "tokstress/stats/summary.hpp"
#include "tokstress/time.hpp"

namespace tokstress::stats {

/// Turns per-request records plus the merged ITL/schedule-delay histograms into a `RunSummary`.
/// A pure function of its inputs (no I/O, no clock reads), so it is directly unit-testable with
/// synthetic records - which is how the goodput acceptance criterion is checked without a server.
class Aggregator {
public:
    /// `records` should already be filtered to "measured" (warm-up excluded; truncated requests
    /// are included here so they are counted, but they carry no latency - see RequestRecord).
    /// `measurement_window` is the configured measurement duration (duration - warmup), used for
    /// req/s and tok/s; it is a parameter rather than derived from timestamps so tests control it
    /// exactly.
    [[nodiscard]] static RunSummary aggregate(std::span<const RequestRecord> records,
                                              const Histogram& itl, const Histogram& schedule_delay,
                                              const Slo& slo, Duration measurement_window);

    /// Sets `summary.prepare_waits` and `worst_worker_blocked_share` from each worker's waits.
    static void add_prepare_waits(RunSummary& summary, std::span<const PrepareWaits> per_worker,
                                  Duration measurement_window);
};

}  // namespace tokstress::stats
