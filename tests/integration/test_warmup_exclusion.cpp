#include <gtest/gtest.h>

#include "test_helpers.hpp"
#include "tokstress/engine/engine.hpp"
#include "tokstress/report/reporter.hpp"

using namespace tokstress;

// Acceptance criterion: "warm-up requests are excluded from statistics." The mock is configured
// to be slow only for its first N accepted requests (long enough to cover the whole warm-up
// window at this concurrency), then fast for the rest - so if warm-up exclusion were broken,
// the measured TTFT would be dragged toward the slow value.
TEST(WarmupExclusionIntegration, SlowWarmupDoesNotAffectMeasuredStatistics) {
    mock::MockConfig mock_cfg;
    mock_cfg.ttft = std::chrono::milliseconds(10);  // the "fast" steady-state value
    mock_cfg.slow_ttft = std::chrono::milliseconds(300);
    // Must stay safely *below* the client's warmup window below, not above it: the server's
    // slow clock starts ticking slightly before the client's (server.start() happens first),
    // so a slow_duration longer than warmup would let slow-profile responses leak into
    // requests the client itself considers past warmup. 100ms of margin comfortably absorbs
    // that startup gap on localhost.
    mock_cfg.slow_duration = std::chrono::milliseconds(400);
    mock_cfg.itl = std::chrono::milliseconds(5);
    mock_cfg.output_tokens = 4;
    mock::MockServer server(mock_cfg);
    server.start();

    RunConfig cfg = test::config_for(server);
    cfg.concurrency = 8;
    cfg.warmup = std::chrono::milliseconds(500);
    cfg.duration = std::chrono::seconds(2);  // measurement window, after warmup

    engine::Engine engine(cfg);
    report::Reporter null_reporter;
    const auto summary = engine.run(null_reporter);

    ASSERT_GT(summary.ttft.count, 0);
    EXPECT_LT(tokstress::to_millis(summary.ttft.max), 150.0)
        << "a 300ms warm-up-only TTFT must not appear anywhere in the measured statistics, "
           "including the max";
    EXPECT_NEAR(tokstress::to_millis(summary.ttft.p50), 10.0, 5.0);
}
