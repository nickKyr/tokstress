#pragma once

#include "tokstress/stats/histogram.hpp"
#include "tokstress/time.hpp"

namespace tokstress::stats {

/// The five numbers every latency metric is reported as (mean, p50, p90, p99, max), read out of
/// an `Histogram` once at the end of a run.
struct Percentiles {
    Duration mean{0};
    Duration p50{0};
    Duration p90{0};
    Duration p99{0};
    Duration max{0};
    std::int64_t count = 0;
};

[[nodiscard]] inline Percentiles percentiles_from(const Histogram& h) {
    Percentiles p;
    p.count = h.count();
    if (p.count == 0) {
        return p;
    }
    p.mean = Duration(static_cast<Duration::rep>(h.mean()));
    p.p50 = Duration(h.value_at_percentile(50.0));
    p.p90 = Duration(h.value_at_percentile(90.0));
    p.p99 = Duration(h.value_at_percentile(99.0));
    p.max = Duration(h.max());
    return p;
}

}  // namespace tokstress::stats
