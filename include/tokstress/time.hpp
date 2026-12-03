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

/// "No limit" as a duration: far enough away to never pass, near enough that arithmetic with it
/// cannot overflow.
inline constexpr Duration kNoLimit = std::chrono::hours(24 * 365 * 100);

/// When a timeout started at `start` expires. 0 means no limit, for every timeout.
[[nodiscard]] constexpr TimePoint deadline_after(TimePoint start, Duration timeout) noexcept {
    return start + (timeout <= Duration::zero() || timeout > kNoLimit ? kNoLimit : timeout);
}

/// Converts a Duration to whole milliseconds for display/serialization; never used on the
/// recording hot path (which stores raw nanosecond counts).
[[nodiscard]] inline double to_millis(Duration d) noexcept {
    return std::chrono::duration<double, std::milli>(d).count();
}

}  // namespace tokstress
