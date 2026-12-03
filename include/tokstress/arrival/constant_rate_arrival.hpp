#pragma once

#include <cmath>
#include <cstdint>
#include <optional>

#include "tokstress/arrival/arrival_process.hpp"

namespace tokstress::arrival {

/// Open-loop, deterministic: one global schedule with slot `i` at `t0 + i / rate_per_s`, shared by
/// all workers. Worker `w` of `W` takes the slots with `i % W == w`, so no two workers ever send at
/// the same instant (W independent clocks at `rate / W` would all fire together). Times are
/// computed from the slot index, so rounding does not accumulate.
class ConstantRateArrival final : public ArrivalProcess {
public:
    explicit ConstantRateArrival(double rate_per_s, unsigned worker = 0, unsigned workers = 1)
        : rate_per_s_(rate_per_s), slot_(worker), workers_(workers) {}

    [[nodiscard]] TimePoint next(TimePoint previous_scheduled) override {
        if (!start_) {
            start_ = previous_scheduled;  // the first call passes t0
        }
        const double offset_ns = static_cast<double>(slot_) * 1e9 / rate_per_s_;
        slot_ += workers_;
        return *start_ + Duration(std::llround(offset_ns));
    }
    [[nodiscard]] bool is_closed_loop() const override { return false; }

private:
    double rate_per_s_;
    std::uint64_t slot_;
    unsigned workers_;
    std::optional<TimePoint> start_;
};

}  // namespace tokstress::arrival
