#include "tokstress/net/retry_after.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstdint>

namespace tokstress::net {

namespace {

[[nodiscard]] std::optional<int> parse_int(std::string_view s) {
    int value = 0;
    const auto res = std::from_chars(s.data(), s.data() + s.size(), value);
    if (res.ec != std::errc{} || res.ptr != s.data() + s.size() || value < 0) {
        return std::nullopt;
    }
    return value;
}

/// IMF-fixdate, the only HTTP date format servers may generate (RFC 9110, 5.6.7), as seconds since
/// the epoch. Never a `system_clock::time_point`: libstdc++ counts those in int64 nanoseconds,
/// which end in 2262, and a server may send any year up to 9999.
[[nodiscard]] std::optional<std::int64_t> parse_http_date(std::string_view s) {
    static constexpr std::array<std::string_view, 12> kMonths = {
        "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    if (s.size() != 29 || s.substr(3, 2) != ", " || s.substr(25) != " GMT" || s[19] != ':' ||
        s[22] != ':') {
        return std::nullopt;
    }
    const auto* const month = std::find(kMonths.begin(), kMonths.end(), s.substr(8, 3));
    const auto day = parse_int(s.substr(5, 2));
    const auto year = parse_int(s.substr(12, 4));
    const auto hour = parse_int(s.substr(17, 2));
    const auto minute = parse_int(s.substr(20, 2));
    const auto second = parse_int(s.substr(23, 2));
    if (month == kMonths.end() || !day || !year || !hour || !minute || !second || *hour > 23 ||
        *minute > 59 || *second > 60) {
        return std::nullopt;
    }
    const std::chrono::year_month_day date{
        std::chrono::year{*year},
        std::chrono::month{static_cast<unsigned>(month - kMonths.begin()) + 1U},
        std::chrono::day{static_cast<unsigned>(*day)}};
    if (!date.ok()) {
        return std::nullopt;
    }
    const std::chrono::seconds days{std::chrono::sys_days{date}.time_since_epoch()};
    return days.count() + std::int64_t{*hour} * 3600 + std::int64_t{*minute} * 60 + *second;
}

}  // namespace

std::optional<Duration> parse_retry_after(std::string_view value,
                                          std::chrono::system_clock::time_point now) {
    const bool number =
        !value.empty() && std::all_of(value.begin(), value.end(),
                                      [](unsigned char c) { return std::isdigit(c) != 0; });
    if (number) {
        const auto limit = std::chrono::duration_cast<std::chrono::seconds>(kMaxRetryAfter).count();
        long long seconds = 0;
        const auto res = std::from_chars(value.data(), value.data() + value.size(), seconds);
        if (res.ec != std::errc{}) {
            return kMaxRetryAfter;  // too large for the type
        }
        return std::chrono::seconds(std::min<long long>(seconds, limit));
    }
    const auto date = parse_http_date(value);
    if (!date) {
        return std::nullopt;
    }
    // All in whole seconds until the delay is clamped: a date far ahead overflows nanoseconds.
    const std::int64_t now_s =
        std::chrono::floor<std::chrono::seconds>(now.time_since_epoch()).count();
    const std::int64_t limit_s = std::chrono::ceil<std::chrono::seconds>(kMaxRetryAfter).count();
    const std::int64_t wait_s = std::clamp<std::int64_t>(*date - now_s, 0, limit_s);
    return std::chrono::duration_cast<Duration>(std::chrono::seconds{wait_s});
}

}  // namespace tokstress::net
