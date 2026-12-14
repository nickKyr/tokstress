#include <gtest/gtest.h>

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "exact_overhead.hpp"
#include "test_helpers.hpp"
#include "tokstress/engine/engine.hpp"
#include "tokstress/event_loop.hpp"
#include "tokstress/report/reporter.hpp"

using namespace tokstress;
using namespace std::chrono_literals;

// Acceptance criterion: measured TTFT/TPOT within 1 ms of the mock's configured delays, judged on
// the exact median over the requests (exact_overhead.hpp; the summary's histogram p50 moves in
// 0.262 ms steps at 500 ms and is printed next to it). The mock's own send delay is measured
// separately; a run in which the mock itself was late says nothing about the client and is
// skipped as invalid.

namespace {

constexpr Duration kTolerance = 1ms;
constexpr Duration kMaxMockSendDelay = 200us;

/// TOKSTRESS_REQUIRE_VALID=1 turns an invalid run into a failure: CI must not pass by skipping.
[[nodiscard]] bool require_valid() {
    const char* value = std::getenv("TOKSTRESS_REQUIRE_VALID");
    return value != nullptr && std::string_view(value) == "1";
}

void expect_accurate(const mock::MockConfig& mock_cfg, unsigned streams, Duration warmup,
                     double max_requests_per_s) {
    mock::MockServer server(mock_cfg);
    server.start();

    RunConfig cfg = test::config_for(server);
    cfg.concurrency = streams;
    cfg.duration = 3s;
    cfg.warmup = warmup;
    cfg.workers = 8;

    test::RecordingReporter recorder;
    const auto summary = engine::Engine(cfg).run(recorder);
    const auto mock_delay = server.send_delay();
    const auto exact = test::exact_overhead(recorder.records(), mock_cfg.ttft, mock_cfg.itl);
    ASSERT_TRUE(exact.ttft.has_value());
    ASSERT_TRUE(exact.tpot.has_value());

    std::cout << streams << " streams, " << summary.requests_per_s
              << " req/s: ttft p50=" << to_millis(summary.ttft.p50) << " ms (configured "
              << to_millis(mock_cfg.ttft) << "), tpot p50=" << to_millis(summary.tpot.p50)
              << " ms (configured " << to_millis(mock_cfg.itl)
              << "), mock send delay p50=" << to_millis(mock_delay.p50) << " ms\n"
              << "  overhead exact (median of " << exact.ttft_samples
              << " requests): ttft=" << to_millis(*exact.ttft)
              << " ms, tpot=" << to_millis(*exact.tpot)
              << " ms; histogram p50: ttft=" << to_millis(summary.ttft.p50 - mock_cfg.ttft)
              << " ms, tpot=" << to_millis(summary.tpot.p50 - mock_cfg.itl) << " ms\n";

    // Ends up in the JUnit/XML report, for CI artifacts.
    testing::Test::RecordProperty("ttft_overhead_ms_exact", std::to_string(to_millis(*exact.ttft)));
    testing::Test::RecordProperty("tpot_overhead_ms_exact", std::to_string(to_millis(*exact.tpot)));
    testing::Test::RecordProperty("ttft_overhead_ms",
                                  std::to_string(to_millis(summary.ttft.p50 - mock_cfg.ttft)));
    testing::Test::RecordProperty("tpot_overhead_ms",
                                  std::to_string(to_millis(summary.tpot.p50 - mock_cfg.itl)));
    testing::Test::RecordProperty("mock_send_delay_ms", std::to_string(to_millis(mock_delay.p50)));
    testing::Test::RecordProperty("requests_per_s", std::to_string(summary.requests_per_s));
    testing::Test::RecordProperty("errors", std::to_string(summary.error_count()));

    ASSERT_GT(summary.succeeded, 0U);
    EXPECT_EQ(summary.error_count(), 0U);
    ASSERT_GT(mock_delay.count, 0U);
    if (mock_delay.p50 > kMaxMockSendDelay) {
        if (require_valid()) {
            FAIL() << "invalid run (TOKSTRESS_REQUIRE_VALID=1): mock send delay p50 is "
                   << to_millis(mock_delay.p50) << " ms, limit " << to_millis(kMaxMockSendDelay);
        }
        GTEST_SKIP() << "invalid run: the mock itself sent first tokens "
                     << to_millis(mock_delay.p50) << " ms late (p50)";
    }
    EXPECT_LE(summary.requests_per_s, max_requests_per_s);
    EXPECT_LE(std::chrono::abs(*exact.ttft), kTolerance);
    EXPECT_LE(std::chrono::abs(*exact.tpot), kTolerance);
}

}  // namespace

TEST(AccuracyIntegration, WithinOneMillisecondAt100Streams) {
    mock::MockConfig mock_cfg;
    mock_cfg.ttft = 50ms;
    mock_cfg.itl = 10ms;
    mock_cfg.output_tokens = 5;
    expect_accurate(mock_cfg, 100, 1s, 1200.0);
}

TEST(AccuracyIntegration, WithinOneMillisecondAt2000StreamsWhenHeavyTestsEnabled) {
    if (std::getenv("TOKSTRESS_HEAVY_TESTS") == nullptr) {
        GTEST_SKIP() << "set TOKSTRESS_HEAVY_TESTS=1 to run the 2000-stream accuracy case";
    }
    mock::MockConfig mock_cfg;
    mock_cfg.ttft = 500ms;
    mock_cfg.itl = 50ms;
    mock_cfg.output_tokens = 5;
    mock_cfg.ttft_jitter = 200ms;  // during warm-up only: staggers the streams
    mock_cfg.jitter_duration = 1500ms;
    expect_accurate(mock_cfg, 2000, 3s, 3000.0);
}

// --- the mock's own timing -------------------------------------------------------------------

TEST(MockTiming, SendDelayCoversEveryResponseAndIsNeverEarly) {
    mock::MockConfig mock_cfg;
    mock_cfg.ttft = 20ms;
    mock_cfg.itl = 1ms;
    mock_cfg.output_tokens = 3;
    for (const Duration spin : {Duration(2ms), Duration::zero()}) {
        mock_cfg.spin = spin;
        mock::MockServer server(mock_cfg);
        server.start();
        EXPECT_EQ(server.send_delay().count, 0U);
        RunConfig cfg = test::config_for(server);
        cfg.duration = 300ms;
        report::Reporter reporter;
        const auto summary = engine::Engine(cfg).run(reporter);
        const auto delay = server.send_delay();
        EXPECT_EQ(delay.count, summary.total_requests);
        EXPECT_GE(delay.p50, Duration::zero());
        EXPECT_LE(delay.p50, delay.p90);
        EXPECT_LE(delay.p90, delay.p99);
        EXPECT_LE(delay.p99, delay.max);
    }
}

TEST(MockTiming, JitterStopsAfterJitterDuration) {
    mock::MockConfig mock_cfg;
    mock_cfg.ttft = 20ms;
    mock_cfg.itl = 1ms;
    mock_cfg.output_tokens = 2;
    mock_cfg.ttft_jitter = 20ms;
    mock_cfg.jitter_duration = 300ms;
    mock::MockServer server(mock_cfg);
    server.start();
    RunConfig cfg = test::config_for(server);
    cfg.warmup = 500ms;  // covers the jittered part
    report::Reporter reporter;
    const auto summary = engine::Engine(cfg).run(reporter);
    ASSERT_GT(summary.ttft.count, 0U);
    // With +/-20 ms jitter half the responses would come early; without it none can.
    EXPECT_GE(to_millis(summary.ttft.p50), 19.9);
    EXPECT_LT(to_millis(summary.ttft.p90), 39.0);
}

TEST(MockTiming, StopsPromptlyWithResponsesPending) {
    mock::MockConfig mock_cfg;
    mock_cfg.ttft = 1h;
    RunConfig cfg;
    {
        mock::MockServer server(mock_cfg);
        server.start();
        cfg = test::config_for(server);
        cfg.duration = 200ms;
        cfg.ttft_timeout = 100ms;
        report::Reporter reporter;
        (void)engine::Engine(cfg).run(reporter);
    }  // must neither hang nor touch freed state (sanitizer builds)
    SUCCEED();
}

// `--precise-timers` promises sends within 0.5 ms of their schedule. Only meaningful in a Release
// build on a quiet machine, so it runs only where TOKSTRESS_REQUIRE_VALID=1 is set: the accuracy
// job. Elsewhere the unit test RunPrecise.TimersFireInOrderNeverEarlyAndRoughlyOnTime checks
// behaviour.
TEST(AccuracyIntegration, PreciseTimersFireWithinHalfAMillisecond) {
    if (!require_valid()) {
        GTEST_SKIP() << "timer precision is checked by the accuracy job (Release build, "
                        "TOKSTRESS_REQUIRE_VALID=1)";
    }
    std::vector<Duration> late;
    for (int i = 0; i < 21; ++i) {
        asio::io_context io;
        asio::steady_timer timer(io, 10ms);
        const TimePoint due = timer.expiry();
        std::optional<TimePoint> pending = due;
        timer.async_wait([&](const asio::error_code&) {
            late.push_back(tokstress::now() - due);
            pending.reset();
        });
        run_precise(io, kDefaultSpin, [&] { return pending; });
    }
    ASSERT_EQ(late.size(), 21U);
    std::sort(late.begin(), late.end());
    const double median_ms = to_millis(late[late.size() / 2]);
    testing::Test::RecordProperty("precise_timer_late_p50_ms", std::to_string(median_ms));
    EXPECT_LT(median_ms, 0.5);  // plain timers: ~1 ms late on macOS
}
