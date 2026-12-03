#pragma once

#include "tokstress/arrival/arrival_process.hpp"

namespace tokstress::arrival {

/// Keeps N requests in flight; the worker launches a replacement the instant one completes. This
/// class exists mainly so `is_closed_loop()` is discoverable through the same interface as the
/// open-loop processes - the worker does not call `next()` in this mode.
class ClosedLoopArrival final : public ArrivalProcess {
public:
    [[nodiscard]] TimePoint next(TimePoint previous_scheduled) override {
        return previous_scheduled;
    }
    [[nodiscard]] bool is_closed_loop() const override { return true; }
};

}  // namespace tokstress::arrival
