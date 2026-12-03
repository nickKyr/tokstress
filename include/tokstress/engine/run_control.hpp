#pragma once

#include <atomic>
#include <cstdint>
#include <string>

#include "tokstress/error.hpp"
#include "tokstress/time.hpp"

namespace tokstress::engine {

/// Cross-worker abort switch: trips once `max_consecutive_errors` requests in a row have failed,
/// counted over all workers (docs/design.md 2.9). Touched once per finished request, never per
/// token. "In a row" is by completion order, which is approximate across threads - good enough to
/// tell a dead server from a flaky one.
class RunControl {
public:
    /// `max_consecutive_errors == 0` disables the limit.
    explicit RunControl(std::uint64_t max_consecutive_errors) : limit_(max_consecutive_errors) {}

    /// Records one finished request; `ErrorKind::None` resets the streak.
    void on_result(ErrorKind kind) {
        if (limit_ == 0) {
            return;
        }
        if (kind == ErrorKind::None) {
            // Load first: in a healthy run this keeps the cache line shared between workers.
            if (streak_.load(std::memory_order_relaxed) != 0) {
                streak_.store(0, std::memory_order_relaxed);
            }
            return;
        }
        if (streak_.fetch_add(1, std::memory_order_relaxed) + 1 < limit_) {
            return;
        }
        if (!claimed_.exchange(true, std::memory_order_relaxed)) {
            abort_kind_ = kind;
            abort_time_ = tokstress::now();
            aborted_.store(true, std::memory_order_release);
        }
    }

    [[nodiscard]] bool aborted() const noexcept { return aborted_.load(std::memory_order_acquire); }

    /// When the limit tripped. Only meaningful once `aborted()` is true.
    [[nodiscard]] TimePoint abort_time() const noexcept { return abort_time_; }

    /// Human-readable cause. Only meaningful once `aborted()` is true.
    [[nodiscard]] std::string abort_reason() const {
        return std::to_string(limit_) +
               " consecutive errors (last: " + std::string(to_string(abort_kind_)) +
               ", see --max-consecutive-errors)";
    }

private:
    std::uint64_t limit_;
    std::atomic<std::uint64_t> streak_{0};
    std::atomic<bool> claimed_{false};
    std::atomic<bool> aborted_{false};
    // Written once, before the release store to `aborted_`.
    ErrorKind abort_kind_ = ErrorKind::None;
    TimePoint abort_time_{};
};

}  // namespace tokstress::engine
