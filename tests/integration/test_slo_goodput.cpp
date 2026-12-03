#include <gtest/gtest.h>

#include "test_helpers.hpp"
#include "tokstress/engine/engine.hpp"
#include "tokstress/report/reporter.hpp"

using namespace tokstress;

// Acceptance criterion:
//   --slo-ttft 500ms --slo-tpot 50ms reports goodput; a test with a known mock latency
//   distribution checks the value. Here the mock's TTFT/ITL are fixed and comfortably inside
//   the configured SLOs, so goodput should be ~1.0; a second case sets the SLO below the mock's
//   configured delay so goodput should be ~0.0 - pinning both directions of the check.
TEST(SloGoodputIntegration, AllRequestsMeetGenerousSlo) {
    mock::MockConfig mock_cfg;
    mock_cfg.ttft = std::chrono::milliseconds(20);
    mock_cfg.itl = std::chrono::milliseconds(5);
    mock_cfg.output_tokens = 6;
    mock::MockServer server(mock_cfg);
    server.start();

    RunConfig cfg = test::config_for(server);
    cfg.slo.ttft = std::chrono::milliseconds(500);
    cfg.slo.tpot = std::chrono::milliseconds(50);
    cfg.duration = std::chrono::milliseconds(500);

    engine::Engine engine(cfg);
    report::Reporter null_reporter;
    const auto summary = engine.run(null_reporter);
    ASSERT_GT(summary.total_requests, 0U);
    ASSERT_TRUE(summary.goodput.has_value());
    EXPECT_DOUBLE_EQ(*summary.goodput, 1.0);
}

TEST(SloGoodputIntegration, NoRequestsMeetAnUnreachableSlo) {
    mock::MockConfig mock_cfg;
    mock_cfg.ttft = std::chrono::milliseconds(100);
    mock_cfg.itl = std::chrono::milliseconds(20);
    mock_cfg.output_tokens = 6;
    mock::MockServer server(mock_cfg);
    server.start();

    RunConfig cfg = test::config_for(server);
    cfg.slo.ttft = std::chrono::milliseconds(5);  // the mock's TTFT alone already exceeds this
    cfg.duration = std::chrono::milliseconds(500);

    engine::Engine engine(cfg);
    report::Reporter null_reporter;
    const auto summary = engine.run(null_reporter);
    ASSERT_GT(summary.total_requests, 0U);
    ASSERT_TRUE(summary.goodput.has_value());
    EXPECT_DOUBLE_EQ(*summary.goodput, 0.0);
}
