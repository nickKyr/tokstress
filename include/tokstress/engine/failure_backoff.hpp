#pragma once

#include <algorithm>
#include <chrono>
#include <optional>

#include "tokstress/time.hpp"

namespace tokstress::engine {

/// How long a closed-loop slot pauses after failed requests: exponential, capped, reset by a
/// success (docs/design.md 2.9).
class FailureBackoff {
public:
    static constexpr Duration kMin = std::chrono::milliseconds(50);
    static constexpr Duration kMax = std::chrono::milliseconds(500);

    void on_success() noexcept { next_ = kMin; }

    /// The pause after one more failure; the server's `retry_after` may extend it beyond `kMax`.
    [[nodiscard]] Duration on_failure(std::optional<Duration> retry_after = std::nullopt) noexcept {
        const Duration delay = std::max(next_, retry_after.value_or(Duration::zero()));
        next_ = std::min(next_ * 2, kMax);
        return delay;
    }

private:
    Duration next_ = kMin;
};

}  // namespace tokstress::engine
