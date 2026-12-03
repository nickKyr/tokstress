#pragma once

#include <chrono>

namespace tokstress {

/// All run timing uses the monotonic steady clock; never wall clock, per the measurement
/// correctness constraint in docs/problem_statement.md.
using Clock = std::chrono::steady_clock;
using TimePoint = Clock::time_point;
using Duration = std::chrono::nanoseconds;

[[nodiscard]] inline TimePoint now() noexcept {
    return Clock::now();
}

/// Converts a Duration to whole milliseconds for display/serialization; never used on the
/// recording hot path (which stores raw nanosecond counts).
[[nodiscard]] inline double to_millis(Duration d) noexcept {
    return std::chrono::duration<double, std::milli>(d).count();
}

}  // namespace tokstress
