#include <gtest/gtest.h>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "tokstress/diagnostics.hpp"
#include "tokstress/net/http_client.hpp"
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

namespace {

/// A failed run whose requests were all answered with `status`, the first with `location`.
stats::RunSummary redirected(std::uint16_t status, std::optional<std::string> location,
                             std::uint64_t count = 10) {
    stats::RunSummary s;
    s.total_requests = count;
    s.errors_by_kind[ErrorKind::HttpError] = count;
    s.http_errors_by_status[status] = count;
    s.redirect_location = std::move(location);
    return s;
}

constexpr std::string_view kChat = "/chat/completions";

}  // namespace

TEST(RedirectHint, AnAbsoluteLocationEndingInTheRouteSuggestsTheUrl) {
    for (const int status : {301, 302, 307, 308}) {
        EXPECT_EQ(report::redirect_hint(redirected(static_cast<std::uint16_t>(status),
                                                   "https://api.example.com/v1/chat/completions"),
                                        "http://api.example.com/v1", kChat),
                  "hint: the server redirected to https://api.example.com/v1/chat/completions: "
                  "use --url https://api.example.com/v1")
            << status;
    }
    EXPECT_EQ(report::redirect_hint(redirected(301, "https://h/v1/completions"), "http://h/v1",
                                    "/completions"),
              "hint: the server redirected to https://h/v1/completions: use --url https://h/v1")
        << "the completions backend's own route";
}

TEST(RedirectHint, ARelativeLocationIsResolvedAgainstTheRequest) {
    EXPECT_EQ(report::redirect_hint(redirected(308, "/api/v1/chat/completions"),
                                    "http://host:8000/v1", kChat),
              "hint: the server redirected to http://host:8000/api/v1/chat/completions: use "
              "--url http://host:8000/api/v1");
    EXPECT_EQ(report::redirect_hint(redirected(301, "//other:9000/v1/chat/completions"),
                                    "https://host/v1", kChat),
              "hint: the server redirected to https://other:9000/v1/chat/completions: use --url "
              "https://other:9000/v1");
    EXPECT_EQ(report::redirect_hint(redirected(307, "completions2"), "http://host/v1/", kChat),
              "hint: the server redirected to http://host/v1/chat/completions2");
}

TEST(RedirectHint, ALocationElsewhereGetsNoUrlSuggestion) {
    // A login page: where the server sent us, but not an endpoint to benchmark.
    EXPECT_EQ(report::redirect_hint(
                  redirected(302, "https://sso.example.com/login?next=%2Fv1%2Fchat%2Fcompletions"),
                  "https://api.example.com/v1", kChat),
              "hint: the server redirected to "
              "https://sso.example.com/login?next=%2Fv1%2Fchat%2Fcompletions");
    EXPECT_EQ(report::redirect_hint(redirected(301, "https://h/v1/chat/completions?x=1"),
                                    "http://h/v1", kChat),
              "hint: the server redirected to https://h/v1/chat/completions?x=1")
        << "a query after the route: --url could not take it";
}

TEST(RedirectHint, A3xxWithoutALocationGetsNoHint) {
    // 304 Not Modified, or a 301 without its header: an http_error, nothing to point to.
    EXPECT_EQ(report::redirect_hint(redirected(304, std::nullopt), "http://h/v1", kChat),
              std::nullopt);
    EXPECT_EQ(report::redirect_hint(redirected(301, std::nullopt), "http://h/v1", kChat),
              std::nullopt);
    RunConfig config;
    config.url = "http://h/v1";
    EXPECT_EQ(report::failure_hint(redirected(304, std::nullopt), config), std::nullopt)
        << "nor the 404 one";
}

TEST(RedirectHint, OnlyForARunThatFailedMostlyOnRedirects) {
    auto mostly_fine = redirected(301, "https://h/v1/chat/completions", 3);
    mostly_fine.succeeded = 100;
    EXPECT_EQ(report::redirect_hint(mostly_fine, "http://h/v1", kChat), std::nullopt);

    auto mostly_other = redirected(301, "https://h/v1/chat/completions", 3);
    mostly_other.errors_by_kind[ErrorKind::ConnectTimeout] = 10;
    EXPECT_EQ(report::redirect_hint(mostly_other, "http://h/v1", kChat), std::nullopt);
}

TEST(RedirectHint, ALongLocationIsCappedAndGetsNoSuggestion) {
    const std::string location = "https://h/" + std::string(10'000, 'a') + "/v1/chat/completions";
    const auto hint = report::redirect_hint(redirected(301, location), "http://h/v1", kChat);
    ASSERT_TRUE(hint.has_value());
    const std::string prefix = "hint: the server redirected to ";
    EXPECT_EQ(hint->size(), prefix.size() + net::kMaxLocationChars) << "no --url: it was cut";
    EXPECT_TRUE(hint->ends_with("...")) << *hint;
}

TEST(FailureHint, TheRedirectHintComesBeforeThe404One) {
    RunConfig config;
    config.url = "http://h/v1";
    EXPECT_EQ(
        report::failure_hint(redirected(301, "https://h/v1/chat/completions"), config),
        "hint: the server redirected to https://h/v1/chat/completions: use --url https://h/v1");
    EXPECT_NE(report::failure_hint(failures(10, 0), config)->find("HTTP 404"), std::string::npos);
}

TEST(PrintableText, ControlCharactersAndEscapeSequencesBecomeQuestionMarks) {
    EXPECT_EQ(printable_text("https://h/\x1b[31mred\x1b[0m\x07", 200), "https://h/?[31mred?[0m?");
    EXPECT_EQ(printable_text("a\tb\r\nc\x7f", 200), "a?b??c?");
    EXPECT_EQ(printable_text("caf\xc3\xa9", 200), "caf??") << "non-ASCII too";
    EXPECT_EQ(printable_text("plain", 200), "plain");
}

TEST(PrintableText, LongTextIsCutToTheLimitWithAnEllipsis) {
    const std::string ten_kb(10'240, 'x');
    const std::string out = printable_text(ten_kb, 200);
    EXPECT_EQ(out.size(), 200U);
    EXPECT_EQ(out, std::string(197, 'x') + "...");
    EXPECT_EQ(printable_text(std::string(200, 'x'), 200), std::string(200, 'x')) << "at the limit";
    EXPECT_EQ(printable_text("abcdef", 2), "..") << "a limit below the ellipsis";
}
