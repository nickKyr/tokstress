#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <span>
#include <utility>
#include <vector>

#include "test_helpers.hpp"
#include "tokstress/engine/engine.hpp"
#include "tokstress/report/reporter.hpp"

using namespace tokstress;

namespace {

class Records final : public report::Reporter {
public:
    void on_finish(const stats::RunSummary& /*summary*/,
                   std::span<const stats::RequestRecord> records) override {
        all.assign(records.begin(), records.end());
    }
    std::vector<stats::RequestRecord> all;
};

/// Most requests that were sent and not yet complete at the same time.
std::size_t peak_in_flight(const std::vector<stats::RequestRecord>& records) {
    std::vector<std::pair<TimePoint, int>> changes;  // +1 sent, -1 completed; ends sort first
    for (const auto& rec : records) {
        if (rec.sent != TimePoint{} && rec.completed != TimePoint{}) {
            changes.emplace_back(rec.sent, 1);
            changes.emplace_back(rec.completed, -1);
        }
    }
    std::sort(changes.begin(), changes.end());
    std::size_t peak = 0;
    long in_flight = 0;
    for (const auto& [at, change] : changes) {
        in_flight += change;
        peak = std::max(peak, static_cast<std::size_t>(std::max(in_flight, 0L)));
    }
    return peak;
}

}  // namespace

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
    Records records;
    const auto summary = engine.run(records);

    // The number of Poisson arrivals in the window is itself Poisson(rate * window), so even a
    // perfect client's rate has a standard deviation of sqrt(rate * window) / window (1.4 req/s
    // here). 4 sigma fails a correct client 1 time in ~16,000 whatever the seed, and still catches
    // one that waits for the slow server: 4 workers x 1 request per 350 ms is ~11 req/s.
    const double window_s = std::chrono::duration<double>(cfg.duration).count();
    const double observed_rate = static_cast<double>(summary.total_requests) / window_s;
    const double sigma = std::sqrt(cfg.rate_per_s * window_s) / window_s;
    EXPECT_NEAR(observed_rate, cfg.rate_per_s, 4.0 * sigma)
        << "observed " << observed_rate << " req/s; schedule must hold even though the mock is "
        << "slower than the inter-arrival gap";
    // Open loop: sends never wait for responses. Waiting, the 4 workers would have at most 4
    // requests in flight; not waiting, about rate x response time = 20/s x 0.35 s = 7 on average.
    EXPECT_GE(peak_in_flight(records.all), 2U * cfg.workers);
    // And the client keeps its own schedule although the server is slow: a client that waited
    // would fall seconds behind (20 requests/s for 11 it could serve); a busy machine makes it
    // tens of milliseconds late, well under one response time.
    const Duration response = mock_cfg.ttft + (mock_cfg.output_tokens - 1) * mock_cfg.itl;
    EXPECT_LT(summary.schedule_delay.p99, response);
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
