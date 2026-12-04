#pragma once

#include <chrono>
#include <optional>
#include <string_view>

#include "tokstress/time.hpp"

namespace tokstress::net {

/// Longer values are cut to this.
inline constexpr Duration kMaxRetryAfter = std::chrono::hours(24);

/// Parses a `Retry-After` value: seconds, or an HTTP date ("Sun, 06 Nov 1994 08:49:37 GMT") taken
/// relative to `now` (zero if it has passed). nullopt if it is neither.
[[nodiscard]] std::optional<Duration> parse_retry_after(std::string_view value,
                                                        std::chrono::system_clock::time_point now);

}  // namespace tokstress::net
