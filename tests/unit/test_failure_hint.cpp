#include <gtest/gtest.h>

#include <cstdint>
#include <string>

#include "tokstress/report/failure_hint.hpp"

using namespace tokstress;

namespace {

/// A summary whose failures are `not_found` HTTP 404s plus `other` failures of kind `other_kind`
/// (with status `other_status` if that kind is an HTTP error).
stats::RunSummary failures(std::uint64_t not_found, std::uint64_t other,
                           ErrorKind other_kind = ErrorKind::Cancelled,
                           std::uint16_t other_status = 0) {
    stats::RunSummary s;
    s.total_requests = not_found + other;
    if (not_found > 0) {
        s.errors_by_kind[ErrorKind::HttpError] += not_found;
        s.http_errors_by_status[404] += not_found;
    }
    if (other > 0) {
        s.errors_by_kind[other_kind] += other;
        if (other_kind == ErrorKind::HttpError) {
            s.http_errors_by_status[other_status] += other;
        }
    }
    return s;
}

}  // namespace

TEST(NotFoundHint, NamesTheV1SuffixTheModelAndTheModelsUrl) {
    const auto hint = report::not_found_hint(failures(10, 0), "http://host:8000");
    ASSERT_TRUE(hint.has_value());
    EXPECT_NE(hint->find("HTTP 404"), std::string::npos) << *hint;
    EXPECT_NE(hint->find("check that --url ends in /v1 (e.g. http://host:8000/v1)"),
              std::string::npos)
        << *hint;
    EXPECT_NE(hint->find("--model matches a model the server serves"), std::string::npos) << *hint;
    EXPECT_NE(hint->find("GET http://host:8000/models lists them"), std::string::npos) << *hint;
}

TEST(NotFoundHint, TheModelsUrlHasNoDoubleSlash) {
    const auto hint = report::not_found_hint(failures(10, 0), "http://host:8000/v1//");
    ASSERT_TRUE(hint.has_value());
    EXPECT_NE(hint->find("GET http://host:8000/v1/models lists them"), std::string::npos) << *hint;
}

TEST(NotFoundHint, MostFailuresBeing404IsEnough) {
    // An aborted run also cancels what is in flight.
    EXPECT_TRUE(report::not_found_hint(failures(100, 8), "http://h/v1").has_value());
    EXPECT_TRUE(
        report::not_found_hint(failures(3, 2, ErrorKind::MidStreamDisconnect), "http://h/v1"));
}

TEST(NotFoundHint, CancelledRequestsAreLeftOutOfTheCount) {
    // Two 404s among 50 cancelled: the 404s are every failure that says anything.
    EXPECT_TRUE(report::not_found_hint(failures(2, 50), "http://h/v1"));
    EXPECT_FALSE(report::not_found_hint(failures(0, 50), "http://h/v1"));
}

TEST(NotFoundHint, ARunWhereMostRequestsSucceedGetsNoHint) {
    stats::RunSummary s = failures(3, 0);
    s.succeeded = 100;
    s.total_requests += 100;
    EXPECT_FALSE(report::not_found_hint(s, "http://h/v1"));
    // Unless it aborted: then the 404s are why.
    s.abort_reason = "no token and no successful request for 10 s";
    EXPECT_TRUE(report::not_found_hint(s, "http://h/v1"));
}

TEST(NotFoundHint, WarmupFailuresCount) {
    // Aborted during --warmup: nothing measured, every failure a warm-up 404.
    stats::RunSummary s;
    s.abort_reason = "no token and no successful request for 1 s";
    s.warmup_errors_by_kind[ErrorKind::HttpError] = 12;
    s.warmup_http_errors_by_status[404] = 12;
    s.warmup_errors_by_kind[ErrorKind::Cancelled] = 4;
    EXPECT_TRUE(report::not_found_hint(s, "http://h/v1"));

    s.warmup_http_errors_by_status = {{500, 12}};
    EXPECT_FALSE(report::not_found_hint(s, "http://h/v1"));
}

TEST(NotFoundHint, OtherStatusesGetNoHint) {
    for (const int status : {400, 401, 403, 429, 500, 503}) {
        EXPECT_FALSE(report::not_found_hint(
            failures(0, 10, ErrorKind::HttpError, static_cast<std::uint16_t>(status)),
            "http://h/v1"))
            << status;
    }
}

TEST(NotFoundHint, OtherFailuresGetNoHint) {
    EXPECT_FALSE(report::not_found_hint(failures(0, 10, ErrorKind::ConnectRefused), "http://h/v1"));
    EXPECT_FALSE(report::not_found_hint(failures(0, 0), "http://h/v1"));
}

TEST(NotFoundHint, A404MinorityGetsNoHint) {
    EXPECT_FALSE(report::not_found_hint(failures(5, 5, ErrorKind::HttpError, 500), "http://h/v1"));
    EXPECT_FALSE(
        report::not_found_hint(failures(1, 50, ErrorKind::MidStreamDisconnect), "http://h/v1"));
}
