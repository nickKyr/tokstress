#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>
#include <utility>

#include "tokstress/engine/prompt_limit.hpp"
#include "tokstress/error.hpp"
#include "tokstress/time.hpp"

namespace tokstress::engine {

/// Cross-worker abort switch, with two causes. `--abort-after`: no token and no success has
/// arrived for `abort_after`, and at least `kMinFailures` requests have failed since the last one,
/// checked whenever a request fails. The prompt limit: the prompts of the requests in flight hold
/// more than `PromptLimit::bytes`, checked whenever a request starts. Whichever trips first is the
/// cause. Relaxed atomics: being off by one request across threads does not matter here.
class RunControl {
public:
    static constexpr std::uint64_t kMinFailures = 3;

    /// `abort_after == 0` disables the first cause, `prompt_limit.bytes == 0` the second.
    explicit RunControl(Duration abort_after, PromptLimit prompt_limit = {})
        : abort_after_(abort_after), prompt_limit_(std::move(prompt_limit)) {}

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
            abort_cause_ = Cause::NoLife;
            abort_kind_ = kind;
            abort_failures_ = failures;
            abort_time_ = now;
            aborted_.store(true, std::memory_order_release);
        }
    }

    /// A request starts, holding `bytes` of prompt until `remove_prompt()`. Trips the abort if the
    /// requests in flight now hold more than the limit. Nothing when there is no limit.
    void add_prompt(std::uint64_t bytes, TimePoint now) {
        if (prompt_limit_.bytes == 0) {
            return;
        }
        const std::uint64_t held =
            prompt_.bytes.fetch_add(bytes, std::memory_order_relaxed) + bytes;
        const std::uint64_t requests = prompt_.requests.fetch_add(1, std::memory_order_relaxed) + 1;
        if (held <= prompt_limit_.bytes) {
            return;
        }
        if (!claimed_.exchange(true, std::memory_order_relaxed)) {
            abort_cause_ = Cause::PromptMemory;
            abort_prompt_bytes_ = held;
            abort_prompt_requests_ = requests;
            abort_time_ = now;
            aborted_.store(true, std::memory_order_release);
        }
    }

    /// The request that `add_prompt(bytes, ...)` counted has ended.
    void remove_prompt(std::uint64_t bytes) noexcept {
        if (prompt_limit_.bytes == 0) {
            return;
        }
        prompt_.bytes.fetch_sub(bytes, std::memory_order_relaxed);
        prompt_.requests.fetch_sub(1, std::memory_order_relaxed);
    }

    /// The prompt bytes of the requests in flight; always 0 without a limit.
    [[nodiscard]] std::uint64_t prompt_bytes_in_flight() const noexcept {
        return prompt_.bytes.load(std::memory_order_relaxed);
    }

    [[nodiscard]] bool aborted() const noexcept { return aborted_.load(std::memory_order_acquire); }

    /// When it tripped. Only meaningful once `aborted()` is true.
    [[nodiscard]] TimePoint abort_time() const noexcept { return abort_time_; }

    /// Human-readable cause. Only meaningful once `aborted()` is true.
    [[nodiscard]] std::string abort_reason() const {
        if (abort_cause_ == Cause::PromptMemory) {
            return prompt_limit_reason(prompt_limit_, abort_prompt_requests_, abort_prompt_bytes_);
        }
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
    enum class Cause { NoLife, PromptMemory };

    /// Apart from the atomics `on_token()` reads for every token: a request start must not
    /// invalidate their cache line.
    struct alignas(64) PromptCounters {
        std::atomic<std::uint64_t> bytes{0};
        std::atomic<std::uint64_t> requests{0};
    };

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
    PromptLimit prompt_limit_;
    TimePoint end_ = TimePoint::max();
    std::atomic<std::int64_t> last_life_{0};  ///< last token or success, or the run start
    std::atomic<std::uint64_t> failures_{0};  ///< since then
    std::atomic<bool> claimed_{false};
    std::atomic<bool> aborted_{false};
    PromptCounters prompt_;
    // Written once, before the release store to `aborted_`.
    Cause abort_cause_ = Cause::NoLife;
    std::uint64_t abort_prompt_bytes_ = 0;
    std::uint64_t abort_prompt_requests_ = 0;
    ErrorKind abort_kind_ = ErrorKind::None;
    std::uint64_t abort_failures_ = 0;
    TimePoint abort_time_{};
};

}  // namespace tokstress::engine
