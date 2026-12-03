#include <gtest/gtest.h>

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
