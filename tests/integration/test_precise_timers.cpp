#include <gtest/gtest.h>

#include <thread>
#include <utility>

#include "test_helpers.hpp"
#include "tokstress/engine/engine.hpp"
#include "tokstress/report/reporter.hpp"

using namespace tokstress;
using namespace std::chrono_literals;

namespace {

RunConfig config(const mock::MockServer& server, LoadMode mode, bool precise) {
    RunConfig cfg = test::config_for(server);
    cfg.mode = mode;
    cfg.rate_per_s = 20.0;
    cfg.workers = 1;
    cfg.duration = 3s;
    cfg.precise_timers = precise;
    return cfg;
}

mock::MockConfig quick_mock() {
    mock::MockConfig mock_cfg;
    mock_cfg.ttft = 10ms;
    mock_cfg.itl = 1ms;
    mock_cfg.output_tokens = 3;
    return mock_cfg;
}

stats::RunSummary run(LoadMode mode, bool precise) {
    mock::MockServer server(quick_mock());
    server.start();
    report::Reporter reporter;
    return engine::Engine(config(server, mode, precise)).run(reporter);
}

/// Runs the same schedule with plain and precise timers at the same time, so that whatever else
/// the machine is doing delays both alike: {plain, precise}.
std::pair<stats::RunSummary, stats::RunSummary> run_side_by_side() {
    mock::MockServer server(quick_mock());
    server.start();
    stats::RunSummary plain;
    std::thread other([&] {
        report::Reporter reporter;
        plain = engine::Engine(config(server, LoadMode::ConstantRate, false)).run(reporter);
    });
    report::Reporter reporter;
    auto precise = engine::Engine(config(server, LoadMode::ConstantRate, true)).run(reporter);
    other.join();
    return {std::move(plain), std::move(precise)};
}

}  // namespace

// How much later than plain timers precise ones may send (schedule_delay p50). On macOS a sleeping
// thread wakes about 1 ms late, so polling wins clearly: precise timers were 0.2 to 1.4 ms earlier
// under load. On Linux plain timers are already punctual, and the polling thread is preempted more
// often when cores are scarce: on 2 busy cores precise timers were up to 0.4 ms later.
#ifdef __APPLE__
constexpr double kMarginMs = 0.25;
#else
constexpr double kMarginMs = 1.0;
#endif

TEST(PreciseTimers, SendsArePunctualAndTheScheduleIsUnchanged) {
    // What --precise-timers must not do is make sends later than plain timers, or change the
    // schedule. Both run at the same time, so a busy machine delays both alike, and the margin is
    // against each other, not a clock.
    const auto [off, on] = run_side_by_side();
    EXPECT_FALSE(off.precise_timers);
    EXPECT_TRUE(on.precise_timers);
    EXPECT_EQ(on.total_requests, off.total_requests);
    EXPECT_EQ(on.error_count(), 0U);
    EXPECT_EQ(off.error_count(), 0U);
    // schedule_delay also covers building the request, which is slow in instrumented builds, so
    // compare with the same build; RunPrecise.* checks the timer lateness itself.
    EXPECT_LT(to_millis(on.schedule_delay.p50), to_millis(off.schedule_delay.p50) + kMarginMs);
}

TEST(PreciseTimers, PoissonAndClosedLoopStillComplete) {
    for (const auto mode : {LoadMode::Poisson, LoadMode::ClosedLoop}) {
        const auto summary = run(mode, true);
        EXPECT_GT(summary.succeeded, 0U);
        EXPECT_EQ(summary.error_count(), 0U);
    }
}
