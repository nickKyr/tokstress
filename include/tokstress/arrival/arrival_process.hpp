#pragma once

#include "tokstress/time.hpp"

namespace tokstress::arrival {

/// Extension point: when to send. `next()` takes the *previous scheduled* time, never `now()`
/// and never a completion time - that signature is what makes coordinated omission structurally
/// impossible to reintroduce by accident (docs/design.md 2.3, 3.2).
class ArrivalProcess {
public:
    virtual ~ArrivalProcess() = default;

    /// `previous_scheduled` is the previous return value, or the run start (t0) on the first call.
    [[nodiscard]] virtual TimePoint next(TimePoint previous_scheduled) = 0;

    /// True for `ClosedLoopArrival`: the worker refills on completion and the returned timeline
    /// is not meaningful (the worker does not call `next()` at all in that mode).
    [[nodiscard]] virtual bool is_closed_loop() const = 0;
};

}  // namespace tokstress::arrival
