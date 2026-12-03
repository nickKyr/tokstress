#pragma once

#include <cstdint>
#include <random>

#include "tokstress/arrival/arrival_process.hpp"

namespace tokstress::arrival {

/// Open-loop Poisson arrivals at `rate_per_s`. Each worker runs an independent
/// `PoissonArrival(rate_per_s / W)`; the superposition of W independent Poisson processes of
/// rate rate/W is exactly Poisson(rate), so the global schedule is correct with no cross-thread
/// coordination (docs/design.md 3.2). Gaps are drawn from `previous_scheduled`, never from
/// `now()`, so a late send does not shift later arrivals - the regression test for coordinated
/// omission in test_arrival.cpp relies on exactly this.
class PoissonArrival final : public ArrivalProcess {
public:
    PoissonArrival(double rate_per_s, std::uint64_t seed) : dist_(rate_per_s), rng_(seed) {}

    [[nodiscard]] TimePoint next(TimePoint previous_scheduled) override {
        const double gap_s = dist_(rng_);
        return previous_scheduled +
               std::chrono::duration_cast<Duration>(std::chrono::duration<double>(gap_s));
    }
    [[nodiscard]] bool is_closed_loop() const override { return false; }

private:
    std::exponential_distribution<double> dist_;
    std::mt19937_64 rng_;
};

}  // namespace tokstress::arrival
