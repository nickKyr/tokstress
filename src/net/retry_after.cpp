#include "tokstress/net/retry_after.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>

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

/// IMF-fixdate, the only HTTP date format servers may generate (RFC 9110, 5.6.7).
[[nodiscard]] std::optional<std::chrono::sys_seconds> parse_http_date(std::string_view s) {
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
    return std::chrono::sys_days{date} + std::chrono::hours{*hour} + std::chrono::minutes{*minute} +
           std::chrono::seconds{*second};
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
    if (*date <= now) {
        return Duration::zero();
    }
    // Compared in seconds: the difference to a date far in the future overflows nanoseconds.
    const auto wait = std::chrono::ceil<std::chrono::seconds>(
        *date - std::chrono::floor<std::chrono::seconds>(now));
    // Also the comparison: in nanoseconds, `wait` would overflow.
    if (wait >= std::chrono::ceil<std::chrono::seconds>(kMaxRetryAfter)) {
        return kMaxRetryAfter;
    }
    return std::chrono::duration_cast<Duration>(wait);
}

}  // namespace tokstress::net
