#include <gtest/gtest.h>

#include "test_helpers.hpp"
#include "tokstress/engine/engine.hpp"
#include "tokstress/report/reporter.hpp"

using namespace tokstress;

// Acceptance criterion:
//   --rate 20 --mode poisson sends requests at 20 +/- 1 req/s over 60s regardless of server
//   latency, verified with a mock configured to respond slowly. Uses a shorter window here to
//   keep the suite fast; test_arrival.cpp separately checks convergence at 200k samples.
TEST(PoissonRateIntegration, HoldsTargetRateAgainstASlowServer) {
    mock::MockConfig mock_cfg;
    mock_cfg.ttft = std::chrono::milliseconds(200);  // deliberately slower than the arrival gap
    mock_cfg.itl = std::chrono::milliseconds(50);
    mock_cfg.output_tokens = 4;
    mock::MockServer server(mock_cfg);
    server.start();

    RunConfig cfg = test::config_for(server);
    cfg.mode = LoadMode::Poisson;
    cfg.rate_per_s = 20.0;
    cfg.duration = std::chrono::seconds(10);
    cfg.workers = 4;

    engine::Engine engine(cfg);
    report::Reporter null_reporter;
    const auto summary = engine.run(null_reporter);

    const double observed_rate = static_cast<double>(summary.total_requests) /
                                 std::chrono::duration<double>(cfg.duration).count();
    EXPECT_NEAR(observed_rate, 20.0, 2.0)
        << "observed " << observed_rate << " req/s; schedule must hold even though the mock is "
        << "slower than the inter-arrival gap";
    // schedule_delay should stay small: the client is not falling behind its own schedule, even
    // though the *server* is slow - that is exactly what open-loop means.
    EXPECT_LT(tokstress::to_millis(summary.schedule_delay.p99), 50.0);
}

TEST(PoissonRateIntegration, ConstantRateModeAlsoHoldsTargetRate) {
    mock::MockConfig mock_cfg;
    mock_cfg.ttft = std::chrono::milliseconds(10);
    mock_cfg.output_tokens = 2;
    mock::MockServer server(mock_cfg);
    server.start();

    RunConfig cfg = test::config_for(server);
    cfg.mode = LoadMode::ConstantRate;
    cfg.rate_per_s = 30.0;
    cfg.duration = std::chrono::seconds(5);
    cfg.workers = 3;

    engine::Engine engine(cfg);
    report::Reporter null_reporter;
    const auto summary = engine.run(null_reporter);
    const double observed_rate = static_cast<double>(summary.total_requests) /
                                 std::chrono::duration<double>(cfg.duration).count();
    EXPECT_NEAR(observed_rate, 30.0, 3.0);
}
