#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>

#include "tokstress/error.hpp"
#include "tokstress/time.hpp"

namespace tokstress::engine {

/// Cross-worker abort switch: trips when no token and no success has arrived for `abort_after`, and
/// at least `kMinFailures` requests have failed since the last one (docs/design.md 2.9). Checked
/// whenever a request fails. Relaxed atomics: being off by one request across threads does not
/// matter here.
class RunControl {
public:
    static constexpr std::uint64_t kMinFailures = 3;

    /// `abort_after == 0` disables it.
    explicit RunControl(Duration abort_after) : abort_after_(abort_after) {}

    /// Call before anything else. `end` is the planned end of the run: failures after it (while
    /// draining) cannot abort a run that is already complete.
    void start(TimePoint t0, TimePoint end) {
        last_life_.store(to_ns(t0), std::memory_order_relaxed);
        end_ = end;
    }

    /// Records a received token. Called for every token, so in a healthy run it only reads shared
    /// state, apart from one write per `kLifeResolution`.
    void on_token(TimePoint now) { on_sign_of_life(now); }

    /// Records one finished request.
    void on_result(ErrorKind kind, TimePoint now) {
        if (kind == ErrorKind::None) {
            on_sign_of_life(now);
            return;
        }
        if (abort_after_ <= Duration::zero() || now >= end_) {
            return;
        }
        const std::uint64_t failures = failures_.fetch_add(1, std::memory_order_relaxed) + 1;
        if (failures < kMinFailures ||
            to_ns(now) - last_life_.load(std::memory_order_relaxed) < abort_after_.count()) {
            return;
        }
        if (!claimed_.exchange(true, std::memory_order_relaxed)) {
            abort_kind_ = kind;
            abort_failures_ = failures;
            abort_time_ = now;
            aborted_.store(true, std::memory_order_release);
        }
    }

    [[nodiscard]] bool aborted() const noexcept { return aborted_.load(std::memory_order_acquire); }

    /// When it tripped. Only meaningful once `aborted()` is true.
    [[nodiscard]] TimePoint abort_time() const noexcept { return abort_time_; }

    /// Human-readable cause. Only meaningful once `aborted()` is true.
    [[nodiscard]] std::string abort_reason() const {
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(abort_after_).count();
        std::string window = std::to_string(ms / 1000) + " s";
        if (ms % 1000 != 0) {
            window = std::to_string(ms) + " ms";
        }
        return "no token and no successful request for " + window + ", and " +
               std::to_string(abort_failures_) +
               " requests failed since (last: " + std::string(to_string(abort_kind_)) +
               ", see --abort-after)";
    }

private:
    static constexpr Duration kLifeResolution = std::chrono::milliseconds(1);

    [[nodiscard]] static std::int64_t to_ns(TimePoint t) {
        return std::chrono::duration_cast<Duration>(t.time_since_epoch()).count();
    }

    void on_sign_of_life(TimePoint now) {
        if (failures_.load(std::memory_order_relaxed) != 0) {
            failures_.store(0, std::memory_order_relaxed);
        }
        const std::int64_t now_ns = to_ns(now);
        if (now_ns - last_life_.load(std::memory_order_relaxed) >= kLifeResolution.count()) {
            last_life_.store(now_ns, std::memory_order_relaxed);
        }
    }

    Duration abort_after_;
    TimePoint end_ = TimePoint::max();
    std::atomic<std::int64_t> last_life_{0};  ///< last token or success, or the run start
    std::atomic<std::uint64_t> failures_{0};  ///< since then
    std::atomic<bool> claimed_{false};
    std::atomic<bool> aborted_{false};
    // Written once, before the release store to `aborted_`.
    ErrorKind abort_kind_ = ErrorKind::None;
    std::uint64_t abort_failures_ = 0;
    TimePoint abort_time_{};
};

}  // namespace tokstress::engine
