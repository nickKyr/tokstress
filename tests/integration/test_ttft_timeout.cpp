#include <gtest/gtest.h>

#include <algorithm>
#include <span>
#include <utility>

#include "test_helpers.hpp"
#include "tokstress/engine/engine.hpp"
#include "tokstress/report/reporter.hpp"

using namespace tokstress;
using namespace std::chrono_literals;

// Each limit, end to end against the mock: --first-byte-timeout bounds the headers, --ttft-timeout
// the first content token (same definition as the TTFT metric), --request-timeout the response.

namespace {

mock::MockConfig fast_mock() {
    mock::MockConfig cfg;
    cfg.ttft = 2ms;
    cfg.itl = 2ms;
    cfg.output_tokens = 6;
    return cfg;
}

class SlowestRequest final : public report::Reporter {
public:
    void on_finish(const stats::RunSummary& /*summary*/,
                   std::span<const stats::RequestRecord> records) override {
        for (const auto& rec : records) {
            slowest = std::max(slowest, rec.completed - rec.scheduled);
        }
    }
    Duration slowest{};
};

struct Outcome {
    stats::RunSummary summary;
    Duration slowest{};
};

Outcome run(const mock::MockConfig& mock_cfg, void (*customize)(RunConfig&)) {
    mock::MockServer server(mock_cfg);
    server.start();
    RunConfig cfg = test::config_for(server);
    cfg.concurrency = 4;
    cfg.abort_after = 0s;
    customize(cfg);
    SlowestRequest reporter;
    auto summary = engine::Engine(cfg).run(reporter);
    return {std::move(summary), reporter.slowest};
}

/// Every request failed as `kind`. Also checks the records' own timing: a late token is labelled
/// `ttft_timeout` too, so the kind alone would not prove that tokstress gave up at the limit.
void expect_all(const Outcome& result, ErrorKind kind) {
    const stats::RunSummary& summary = result.summary;
    EXPECT_LT(result.slowest, 2s) << "must give up at the limit, not when the server does";
    EXPECT_GT(summary.total_requests, 0U);
    EXPECT_EQ(summary.errors_of(kind), summary.total_requests) << to_string(kind);
    EXPECT_EQ(summary.error_count(), summary.total_requests);
    EXPECT_EQ(summary.ttft.count, 0U);
}

}  // namespace

TEST(TtftTimeout, HeadersThenStallIsTtftTimeout) {
    auto mock_cfg = fast_mock();
    mock_cfg.ttft = 10s;  // the mock sends headers at once, then waits
    expect_all(run(mock_cfg,
                   [](RunConfig& c) {
                       c.first_byte_timeout = 5s;
                       c.ttft_timeout = 200ms;
                   }),
               ErrorKind::TtftTimeout);
}

TEST(TtftTimeout, RoleOnlyDeltaIsNotAToken) {
    auto mock_cfg = fast_mock();
    mock_cfg.send_role_chunk = true;
    mock_cfg.ttft = 10s;
    expect_all(run(mock_cfg, [](RunConfig& c) { c.ttft_timeout = 200ms; }), ErrorKind::TtftTimeout);
}

TEST(TtftTimeout, NoHeadersIsFirstByteTimeout) {
    auto mock_cfg = fast_mock();
    mock_cfg.stall = true;
    expect_all(run(mock_cfg, [](RunConfig& c) { c.first_byte_timeout = 200ms; }),
               ErrorKind::FirstByteTimeout);
}

TEST(TtftTimeout, NoHeadersWithEqualLimitsIsFirstByteTimeout) {
    auto mock_cfg = fast_mock();
    mock_cfg.stall = true;
    expect_all(run(mock_cfg,
                   [](RunConfig& c) {  // the defaults are equal too
                       c.first_byte_timeout = 200ms;
                       c.ttft_timeout = 200ms;
                   }),
               ErrorKind::FirstByteTimeout);
}

TEST(TtftTimeout, TokensInTimeButLongResponseIsRequestTimeout) {
    auto mock_cfg = fast_mock();
    mock_cfg.itl = 50ms;
    mock_cfg.output_tokens = 100;
    expect_all(run(mock_cfg,
                   [](RunConfig& c) {
                       c.ttft_timeout = 300ms;  // met, so it must not fire later
                       c.request_timeout = 600ms;
                   }),
               ErrorKind::RequestTimeout);
}

TEST(TtftTimeout, ReasoningTokenMeetsTheLimitAndSetsTtft) {
    auto mock_cfg = fast_mock();
    mock_cfg.send_role_chunk = true;
    mock_cfg.itl = 100ms;  // answer content only starts after 4 reasoning tokens, at ~400 ms
    mock_cfg.output_tokens = 6;
    mock_cfg.reasoning_tokens = 4;
    const auto summary = run(mock_cfg, [](RunConfig& c) { c.ttft_timeout = 300ms; }).summary;
    EXPECT_GT(summary.succeeded, 0U);
    EXPECT_EQ(summary.error_count(), 0U);
    EXPECT_EQ(summary.ttft.count, summary.succeeded);
    EXPECT_LT(to_millis(summary.ttft.max), 300.0);
    EXPECT_EQ(summary.itl.count, summary.succeeded * 5);
}

TEST(TtftTimeout, PerChunkUsageDoesNotHideTheFirstToken) {
    for (const auto backend : {BackendKind::OpenAiChat, BackendKind::OpenAiCompletions}) {
        mock::MockServer server([] {
            auto cfg = fast_mock();
            cfg.continuous_usage = true;
            cfg.itl = 100ms;
            return cfg;
        }());
        server.start();
        RunConfig cfg = test::config_for(server);
        cfg.backend = backend;
        cfg.ttft_timeout = 300ms;
        report::Reporter reporter;
        const auto summary = engine::Engine(cfg).run(reporter);
        EXPECT_GT(summary.succeeded, 0U);
        EXPECT_EQ(summary.error_count(), 0U);
        EXPECT_EQ(summary.ttft.count, summary.succeeded);
        EXPECT_FALSE(summary.tokens_estimated);
        EXPECT_DOUBLE_EQ(summary.mean_output_tokens, 6.0);
    }
}

TEST(TtftTimeout, SuccessfulTtftNeverExceedsTheLimit) {
    auto mock_cfg = fast_mock();
    mock_cfg.ttft = 60ms;  // straddles the limit, so some requests pass and some fail
    mock_cfg.ttft_jitter = 30ms;
    const auto summary = run(mock_cfg, [](RunConfig& c) { c.ttft_timeout = 60ms; }).summary;
    EXPECT_GT(summary.succeeded, 0U);
    EXPECT_GT(summary.errors_of(ErrorKind::TtftTimeout), 0U);
    EXPECT_EQ(summary.errors_of(ErrorKind::TtftTimeout), summary.error_count());
    EXPECT_LE(to_millis(summary.ttft.max), 60.1);  // histogram rounding: 3 significant figures
}

// A complete stream without a token ends the wait for one: it is an empty response, not a TTFT
// timeout (and, without a first token, not a success either).
TEST(TtftTimeout, StreamWithoutAnyTokenIsAnEmptyResponseNotATimeout) {
    auto mock_cfg = fast_mock();
    mock_cfg.output_tokens = 0;
    const auto summary = run(mock_cfg, [](RunConfig&) {}).summary;
    EXPECT_GT(summary.total_requests, 0U);
    EXPECT_EQ(summary.errors_of(ErrorKind::EmptyResponse), summary.total_requests);
    EXPECT_EQ(summary.errors_of(ErrorKind::TtftTimeout), 0U);
    EXPECT_EQ(summary.ttft.count, 0U);
}
