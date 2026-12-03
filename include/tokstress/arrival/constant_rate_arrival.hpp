#pragma once

#include "tokstress/arrival/arrival_process.hpp"

namespace tokstress::arrival {

/// Open-loop, exactly `1 / rate_per_s` apart - deterministic, used mainly for tests that need an
/// exact timeline rather than Poisson's randomness.
class ConstantRateArrival final : public ArrivalProcess {
public:
    explicit ConstantRateArrival(double rate_per_s)
        : gap_(std::chrono::duration_cast<Duration>(
              std::chrono::duration<double>(1.0 / rate_per_s))) {}

    [[nodiscard]] TimePoint next(TimePoint previous_scheduled) override {
        return previous_scheduled + gap_;
    }
    [[nodiscard]] bool is_closed_loop() const override { return false; }

private:
    Duration gap_;
};

}  // namespace tokstress::arrival
