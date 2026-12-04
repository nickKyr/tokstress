#include <gtest/gtest.h>

#include <chrono>
#include <functional>
#include <string>

#include "test_helpers.hpp"
#include "tokstress/engine/engine.hpp"
#include "tokstress/report/reporter.hpp"

using namespace tokstress;

// Acceptance criterion:
//   tokstress --url ... --model m --concurrency 32 --duration 30s
//   runs against the mock server and prints TTFT, TPOT, ITL, E2E percentiles, req/s, tok/s,
//   error rate. This test exercises the same path through the library directly.
TEST(ClosedLoopIntegration, ProducesAllDocumentedMetrics) {
    mock::MockConfig mock_cfg;
    mock_cfg.ttft = std::chrono::milliseconds(15);
    mock_cfg.itl = std::chrono::milliseconds(5);
    mock_cfg.output_tokens = 6;
    mock::MockServer server(mock_cfg);
    server.start();

    RunConfig cfg = test::config_for(server);
    cfg.concurrency = 32;
    cfg.duration = std::chrono::seconds(2);
    ASSERT_TRUE(validate(cfg).empty());

    engine::Engine engine(cfg);
    report::Reporter null_reporter;
    const auto summary = engine.run(null_reporter);

    EXPECT_GT(summary.total_requests, 0U);
    EXPECT_EQ(summary.succeeded, summary.total_requests);
    EXPECT_EQ(summary.error_count(), 0U);
    EXPECT_GT(summary.ttft.count, 0);
    EXPECT_GT(summary.tpot.count, 0);
    EXPECT_GT(summary.itl.count, 0);
    EXPECT_GT(summary.e2e.count, 0);
    EXPECT_GT(summary.requests_per_s, 0.0);
    EXPECT_GT(summary.output_tokens_per_s, 0.0);
    EXPECT_DOUBLE_EQ(summary.error_rate(), 0.0);
}

TEST(ClosedLoopIntegration, ScalesAcrossMultipleWorkers) {
    mock::MockConfig mock_cfg;
    mock_cfg.ttft = std::chrono::milliseconds(5);
    mock_cfg.itl = std::chrono::milliseconds(2);
    mock_cfg.output_tokens = 4;
    mock::MockServer server(mock_cfg);
    server.start();

    RunConfig cfg = test::config_for(server);
    cfg.concurrency = 16;
    cfg.workers = 4;
    cfg.duration = std::chrono::seconds(1);

    engine::Engine engine(cfg);
    report::Reporter null_reporter;
    const auto summary = engine.run(null_reporter);
    EXPECT_GT(summary.total_requests, 0U);
    EXPECT_EQ(summary.error_count(), 0U);
}

// --- backoff after failures: anything that fails fast used to become a hot loop ------------------

namespace {

using namespace std::chrono_literals;

constexpr unsigned kSlots = 2;
/// In 1 s: sends at 0, 50, 150, 350, 750 ms.
constexpr std::uint64_t kMaxAttemptsPerSecond = 5U * kSlots;

stats::RunSummary run_failing(const mock::MockConfig& mock_cfg,
                              const std::function<void(RunConfig&)>& adjust = {}) {
    mock::MockServer server(mock_cfg);
    server.start();
    RunConfig cfg = test::config_for(server);
    cfg.concurrency = kSlots;
    cfg.duration = 1s;
    if (adjust) {
        adjust(cfg);
    }
    report::Reporter reporter;
    return engine::Engine(cfg).run(reporter);
}

mock::MockConfig instant_mock() {
    mock::MockConfig cfg;
    cfg.ttft = 0ms;
    cfg.itl = 0ms;
    cfg.output_tokens = 2;
    return cfg;
}

mock::MockConfig rejecting_mock(int status, const std::string& retry_after = {}) {
    auto cfg = instant_mock();
    cfg.error_status = status;
    cfg.error_probability = 1.0;
    cfg.retry_after = retry_after;
    return cfg;
}

void expect_bounded(const stats::RunSummary& summary) {
    EXPECT_EQ(summary.error_count(), summary.total_requests);
    EXPECT_GE(summary.total_requests, 2U * kSlots) << "it keeps trying";
    EXPECT_LE(summary.total_requests, kMaxAttemptsPerSecond);
}

}  // namespace

TEST(ClosedLoopBackoff, HttpErrors) {
    for (const int status : {400, 429, 500, 503}) {
        SCOPED_TRACE(status);
        expect_bounded(run_failing(rejecting_mock(status)));
    }
}

TEST(ClosedLoopBackoff, TinyTimeouts) {
    auto slow = instant_mock();
    slow.ttft = 200ms;
    const auto ttft = run_failing(slow, [](RunConfig& cfg) { cfg.ttft_timeout = 1ms; });
    expect_bounded(ttft);
    EXPECT_EQ(ttft.timed_out(), ttft.total_requests);
    expect_bounded(run_failing(slow, [](RunConfig& cfg) { cfg.request_timeout = 1ms; }));
    // The mock sends its headers before the TTFT delay: only a silent server has no first byte.
    auto silent = instant_mock();
    silent.stall = true;
    expect_bounded(run_failing(silent, [](RunConfig& cfg) { cfg.first_byte_timeout = 1ms; }));
}

TEST(ClosedLoopBackoff, BrokenStreams) {
    auto incomplete = instant_mock();
    incomplete.end_stream_after_tokens = 1;
    expect_bounded(run_failing(incomplete));
    auto cut = instant_mock();
    cut.disconnect_after_tokens = 1;
    expect_bounded(run_failing(cut));
    auto no_usage = instant_mock();
    no_usage.include_usage = false;
    expect_bounded(
        run_failing(no_usage, [](RunConfig& cfg) { cfg.tokens_from = TokensFrom::UsageStrict; }));
}

TEST(ClosedLoopBackoff, RetryAfterIsHonouredOn429And503Only) {
    for (const int status : {429, 503}) {
        EXPECT_EQ(run_failing(rejecting_mock(status, "30")).total_requests, kSlots) << status;
    }
    expect_bounded(run_failing(rejecting_mock(500, "30")));
    expect_bounded(run_failing(rejecting_mock(503, "0")));
    expect_bounded(run_failing(rejecting_mock(503, "soon")));
}

TEST(ClosedLoopBackoff, RetryAfterDelaysTheNextRequest) {
    // 1 s of Retry-After in a 1.5 s run: one more request per slot.
    const auto summary =
        run_failing(rejecting_mock(503, "1"), [](RunConfig& cfg) { cfg.duration = 1500ms; });
    EXPECT_EQ(summary.total_requests, 2U * kSlots);
}

TEST(ClosedLoopBackoff, RecoversAtFullSpeedOnceRequestsSucceed) {
    auto cfg = rejecting_mock(503);
    cfg.error_duration = 300ms;
    const auto summary = run_failing(cfg);
    EXPECT_GT(summary.succeeded, 50U) << "no pause after a success";
    EXPECT_LE(summary.error_count(), 4U * kSlots);
}

TEST(ClosedLoopBackoff, OpenLoopKeepsItsSchedule) {
    for (const auto mode : {LoadMode::ConstantRate, LoadMode::Poisson}) {
        const auto summary = run_failing(rejecting_mock(503, "30"), [mode](RunConfig& cfg) {
            cfg.mode = mode;
            cfg.rate_per_s = 100.0;
        });
        EXPECT_NEAR(static_cast<double>(summary.total_requests), 100.0,
                    mode == LoadMode::ConstantRate ? 1.0 : 40.0);
    }
}
