#include <gtest/gtest.h>

#include <chrono>

#include "tokstress/engine/failure_backoff.hpp"
#include "tokstress/net/retry_after.hpp"

using namespace tokstress;
using namespace std::chrono_literals;
using engine::FailureBackoff;

TEST(FailureBackoff, DoublesUpToTheCapAndResetsOnSuccess) {
    FailureBackoff backoff;
    for (const auto expected : {50ms, 100ms, 200ms, 400ms, 500ms, 500ms}) {
        EXPECT_EQ(backoff.on_failure(), expected);
    }
    backoff.on_success();
    EXPECT_EQ(backoff.on_failure(), 50ms);
}

TEST(FailureBackoff, RetryAfterOnlyExtendsThePause) {
    FailureBackoff backoff;
    EXPECT_EQ(backoff.on_failure(0s), 50ms) << "Retry-After: 0 must not mean a hot loop";
    EXPECT_EQ(backoff.on_failure(2s), 2s) << "beyond the cap";
    EXPECT_EQ(backoff.on_failure(1ms), 200ms) << "the backoff kept growing meanwhile";
}

namespace {
// 1994-11-06 08:49:37 UTC
constexpr auto kNow = std::chrono::system_clock::time_point(
    std::chrono::duration_cast<std::chrono::system_clock::duration>(784111777s));
}  // namespace

TEST(ParseRetryAfter, Seconds) {
    EXPECT_EQ(net::parse_retry_after("0", kNow), Duration(0s));
    EXPECT_EQ(net::parse_retry_after("120", kNow), Duration(120s));
    EXPECT_EQ(net::parse_retry_after("86401", kNow), net::kMaxRetryAfter);
    EXPECT_EQ(net::parse_retry_after("99999999999999999999999", kNow), net::kMaxRetryAfter);
}

TEST(ParseRetryAfter, HttpDate) {
    EXPECT_EQ(net::parse_retry_after("Sun, 06 Nov 1994 08:49:40 GMT", kNow), Duration(3s));
    EXPECT_EQ(net::parse_retry_after("Sun, 06 Nov 1994 08:49:37 GMT", kNow), Duration(0s));
    EXPECT_EQ(net::parse_retry_after("Sat, 05 Nov 1994 08:49:37 GMT", kNow), Duration(0s));
    EXPECT_EQ(net::parse_retry_after("Fri, 31 Dec 9999 23:59:59 GMT", kNow), net::kMaxRetryAfter);
}

// libstdc++'s system_clock counts int64 nanoseconds, which end on 2262-04-11; libc++ (macOS) counts
// microseconds. Dates past that must still be capped, not wrap to the past.
TEST(ParseRetryAfter, DatesPastTheEndOfNanosecondTimeAreCapped) {
    EXPECT_EQ(net::parse_retry_after("Sat, 12 Apr 2262 00:00:00 GMT", kNow), net::kMaxRetryAfter);
    EXPECT_EQ(
        net::parse_retry_after("Sat, 12 Apr 2262 00:00:00 GMT", std::chrono::system_clock::now()),
        net::kMaxRetryAfter);
    EXPECT_EQ(
        net::parse_retry_after("Fri, 31 Dec 9999 23:59:59 GMT", std::chrono::system_clock::now()),
        net::kMaxRetryAfter);
}

TEST(ParseRetryAfter, DatesInThePastMeanNoWait) {
    EXPECT_EQ(net::parse_retry_after("Sun, 06 Nov 1994 08:49:36 GMT", kNow), Duration(0s));
    EXPECT_EQ(net::parse_retry_after("Mon, 01 Jan 1900 00:00:00 GMT", kNow), Duration(0s))
        << "before the epoch";
    EXPECT_EQ(
        net::parse_retry_after("Thu, 01 Jan 1970 00:00:00 GMT", std::chrono::system_clock::now()),
        Duration(0s));
}

TEST(ParseRetryAfter, DatesAreCappedAtTheLimitToTheSecond) {
    EXPECT_EQ(net::parse_retry_after("Mon, 07 Nov 1994 08:49:36 GMT", kNow), Duration(86399s));
    EXPECT_EQ(net::parse_retry_after("Mon, 07 Nov 1994 08:49:37 GMT", kNow), net::kMaxRetryAfter);
    EXPECT_EQ(net::parse_retry_after("Mon, 07 Nov 1994 08:49:38 GMT", kNow), net::kMaxRetryAfter);
}

TEST(ParseRetryAfter, ADateCountsFromTheStartOfTheCurrentSecond) {
    const auto later =
        kNow + std::chrono::duration_cast<std::chrono::system_clock::duration>(999ms);
    EXPECT_EQ(net::parse_retry_after("Sun, 06 Nov 1994 08:49:40 GMT", later), Duration(3s));
    EXPECT_EQ(net::parse_retry_after("Sun, 06 Nov 1994 08:49:37 GMT", later), Duration(0s));
}

TEST(ParseRetryAfter, RejectsEverythingElse) {
    for (const char* bad : {"", "-1", "1.5", "soon", "12s", "Sun, 06 Nov 1994 08:49:37 EST",
                            "Sun, 31 Feb 1994 08:49:37 GMT", "Sun, 06 Foo 1994 08:49:37 GMT",
                            "Sun, 06 Nov 1994 24:49:37 GMT", "Sunday, 06-Nov-94 08:49:37 GMT",
                            "Sun, 06 Nov 1994 08:-9:37 GMT", "Fri, 31 Dec 99999 23:59:59 GMT",
                            "Sat, 12 Apr 2262 00:00:00 GMT ", "Sat, 00 Apr 2262 00:00:00 GMT",
                            "Sat, 12 Apr 2262 00:60:00 GMT", "Sat, 12 Apr +262 00:00:00 GMT",
                            "Sat, 12 Apr 2262 00:00:00 UTC"}) {
        EXPECT_FALSE(net::parse_retry_after(bad, kNow).has_value()) << bad;
    }
}
