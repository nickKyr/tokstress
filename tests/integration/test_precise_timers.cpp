#include <gtest/gtest.h>

#include "test_helpers.hpp"
#include "tokstress/engine/engine.hpp"
#include "tokstress/report/reporter.hpp"

using namespace tokstress;
using namespace std::chrono_literals;

namespace {

stats::RunSummary run(LoadMode mode, bool precise) {
    mock::MockConfig mock_cfg;
    mock_cfg.ttft = 10ms;
    mock_cfg.itl = 1ms;
    mock_cfg.output_tokens = 3;
    mock::MockServer server(mock_cfg);
    server.start();
    RunConfig cfg = test::config_for(server);
    cfg.mode = mode;
    cfg.rate_per_s = 20.0;
    cfg.workers = 1;
    cfg.duration = 3s;
    cfg.precise_timers = precise;
    report::Reporter reporter;
    return engine::Engine(cfg).run(reporter);
}

}  // namespace

TEST(PreciseTimers, SendsArePunctualAndTheScheduleIsUnchanged) {
    const auto off = run(LoadMode::ConstantRate, false);
    const auto on = run(LoadMode::ConstantRate, true);
    EXPECT_FALSE(off.precise_timers);
    EXPECT_TRUE(on.precise_timers);
    EXPECT_EQ(on.total_requests, off.total_requests);
    EXPECT_EQ(on.error_count(), 0U);
    // schedule_delay also covers building the request, which is slow in instrumented builds, so
    // compare with the same build; RunPrecise.* checks the timer lateness itself.
    EXPECT_LT(to_millis(on.schedule_delay.p50), to_millis(off.schedule_delay.p50) + 0.25);
}

TEST(PreciseTimers, PoissonAndClosedLoopStillComplete) {
    for (const auto mode : {LoadMode::Poisson, LoadMode::ClosedLoop}) {
        const auto summary = run(mode, true);
        EXPECT_GT(summary.succeeded, 0U);
        EXPECT_EQ(summary.error_count(), 0U);
    }
}
