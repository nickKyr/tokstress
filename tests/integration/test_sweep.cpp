#include <gtest/gtest.h>
#include <unistd.h>

#include <chrono>
#include <filesystem>
#include <string>

#include "test_helpers.hpp"
#include "tokstress/engine/engine.hpp"
#include "tokstress/engine/sweep_runner.hpp"
#include "tokstress/report/run_reporter.hpp"

// Sweep mode end to end against a mock with a knee: `max_parallel` slots, like llama.cpp's
// --parallel, so that TTFT grows once the load exceeds them.

using namespace tokstress;
using namespace std::chrono_literals;

namespace {

/// TTFT 50 ms, then 4 more tokens 10 ms apart: about 90 ms per response.
mock::MockConfig slotted_mock(std::uint32_t slots) {
    mock::MockConfig cfg;
    cfg.ttft = 50ms;
    cfg.itl = 10ms;
    cfg.output_tokens = 5;
    cfg.max_parallel = slots;
    return cfg;
}

stats::RunSummary run_closed_loop(const mock::MockServer& server, unsigned concurrency) {
    RunConfig cfg = test::config_for(server);
    cfg.concurrency = concurrency;
    cfg.duration = 1s;
    cfg.warmup = 300ms;
    engine::Engine engine(cfg);
    report::Reporter null_reporter;
    return engine.run(null_reporter);
}

/// A sweep over 1, 2, 4, 8, 16 against a mock with 4 slots, writing its files to a temporary
/// directory that is removed at the end.
class SweepAgainstFourSlots : public ::testing::Test {
protected:
    void SetUp() override {
        server_.start();
        std::filesystem::remove_all(dir_);
    }
    void TearDown() override { std::filesystem::remove_all(dir_); }

    [[nodiscard]] RunConfig base() const {
        RunConfig cfg = test::config_for(server_);
        cfg.sweep.levels = "1:16:x2";
        cfg.duration = 800ms;
        cfg.warmup = 300ms;
        cfg.output_dir = dir_.string();
        return cfg;
    }

    [[nodiscard]] engine::SweepResult run(const RunConfig& base) const {
        engine::SweepRunner runner(base, [](const RunConfig& step, const engine::StepInfo&) {
            auto reporter = report::make_run_reporter(/*summary_table=*/false);
            engine::Engine engine(step);
            return engine.run(reporter);
        });
        return runner.run();
    }

    mock::MockServer server_{slotted_mock(4)};
    std::filesystem::path dir_ =
        std::filesystem::temp_directory_path() / ("tokstress_sweep_" + std::to_string(::getpid()));
};

}  // namespace

TEST(MockMaxParallel, RequestsBeyondTheSlotsWaitForOne) {
    mock::MockServer server(slotted_mock(2));
    server.start();
    // Within the slots: TTFT is the mock's 50 ms.
    const auto within = run_closed_loop(server, 2);
    ASSERT_GT(within.succeeded, 0U);
    EXPECT_LT(within.ttft.p50, 70ms);
    // Twice as many streams: each waits for a whole response (~90 ms) before its 50 ms TTFT.
    const auto beyond = run_closed_loop(server, 4);
    ASSERT_GT(beyond.succeeded, 0U);
    EXPECT_GT(beyond.ttft.p50, 120ms);
    EXPECT_EQ(beyond.error_count(), 0U);
    // The extra streams add latency, not throughput.
    EXPECT_LT(beyond.requests_per_s, within.requests_per_s * 1.2);
}

TEST_F(SweepAgainstFourSlots, WithAnSloTheKneeIsTheLastLevelWithinTheSlots) {
    RunConfig cfg = base();
    cfg.slo.ttft = 80ms;
    const auto result = run(cfg);
    ASSERT_EQ(result.steps.size(), 4U) << "16 must not run";
    EXPECT_EQ(result.stop, engine::SweepStop::BelowGoodput);
    ASSERT_TRUE(result.knee.has_value());
    EXPECT_EQ(result.steps[*result.knee].level, 4);
    EXPECT_FALSE(result.failed());
    for (const auto& step : result.steps) {
        for (const char* file : {"summary.json", "raw.jsonl", "report.csv"}) {
            EXPECT_TRUE(std::filesystem::exists(std::filesystem::path(step.output_dir) / file))
                << step.output_dir << "/" << file;
        }
    }
    EXPECT_EQ(std::filesystem::path(result.steps[2].output_dir).filename(), "step-03-c4");
}

TEST_F(SweepAgainstFourSlots, WithoutAnSloTheKneeIsWhereThroughputStopsGrowing) {
    const auto result = run(base());
    ASSERT_EQ(result.steps.size(), 4U) << "16 must not run";
    EXPECT_EQ(result.basis, engine::KneeBasis::Throughput);
    EXPECT_EQ(result.stop, engine::SweepStop::Plateau);
    ASSERT_TRUE(result.knee.has_value());
    EXPECT_EQ(result.steps[*result.knee].level, 4);
}
