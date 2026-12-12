#include <gtest/gtest.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <set>
#include <string>
#include <vector>

#include "test_helpers.hpp"
#include "tokstress/engine/engine.hpp"
#include "tokstress/engine/sweep_runner.hpp"
#include "tokstress/report/run_reporter.hpp"

// Sweep mode end to end against a mock with a knee: `max_parallel` slots, like llama.cpp's
// --parallel, so that TTFT grows once the load exceeds them.

using namespace tokstress;
using namespace std::chrono_literals;

namespace {

/// TTFT 100 ms, then 9 more tokens 20 ms apart: about 0.28 s per response, long next to
/// scheduling noise. Records its slot events.
mock::MockConfig slotted_mock(std::uint32_t slots) {
    mock::MockConfig cfg;
    cfg.ttft = 100ms;
    cfg.itl = 20ms;
    cfg.output_tokens = 10;
    cfg.max_parallel = slots;
    cfg.record_slot_events = true;
    return cfg;
}

/// Responses of 0.5 s: TTFT 80 ms, then 21 more tokens 20 ms apart. Long next to the client's
/// turnaround between two requests of a stream (record, take the next request, send it), during
/// which a slot idles when the concurrency equals the slots, so that idle share stays far below
/// the 5% plateau even on a slow 2-core CI runner. With short responses it did not: concurrency 8
/// kept the slots busy with its queue and gained more than 5% over 4.
mock::MockConfig long_slotted_mock(std::uint32_t slots) {
    mock::MockConfig cfg;
    cfg.ttft = 80ms;
    cfg.itl = 20ms;
    cfg.output_tokens = 22;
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

/// A sweep over 1, 2, 4, 8, 16 against a mock with 4 slots of 0.5 s responses, writing its files
/// to a temporary directory that is removed at the end.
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
        // Three response times, starting and ending halfway through one: the requests that count
        // (sent in the window) are the same three per slot at concurrency 4 and 8, however late
        // the client's turnaround makes each send, until it adds up to half a response (250 ms).
        cfg.warmup = 250ms;
        cfg.duration = 1500ms;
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

    mock::MockServer server_{long_slotted_mock(4)};
    std::filesystem::path dir_ =
        std::filesystem::temp_directory_path() / ("tokstress_sweep_" + std::to_string(::getpid()));
};

}  // namespace

TEST(MockMaxParallel, RequestsBeyondTheSlotsWaitForOne) {
    // Causality from the mock's own event order rather than time limits, which a busy machine
    // breaks: at most 2 responses are generated at once, the requests beyond them wait until one
    // ends, and they start in the order they arrived.
    mock::MockServer server(slotted_mock(2));
    server.start();
    const auto within = run_closed_loop(server, 2);
    ASSERT_GT(within.succeeded, 0U);
    const std::size_t first_beyond = server.slot_events().size();
    const auto beyond = run_closed_loop(server, 4);
    ASSERT_GT(beyond.succeeded, 0U);
    EXPECT_EQ(beyond.error_count(), 0U);

    const auto all = server.slot_events();
    const std::vector<mock::SlotEvent> events(
        all.begin() + static_cast<std::ptrdiff_t>(first_beyond), all.end());
    using Kind = mock::SlotEvent::Kind;
    std::size_t generating = 0;
    std::size_t peak = 0;
    std::set<std::uint64_t> queued;          // arrived, not started yet
    std::set<std::uint64_t> slot_freed_for;  // of those, the ones a response ended for since
    std::vector<std::uint64_t> arrival_order;
    std::vector<std::uint64_t> waiter_start_order;
    for (const auto& event : events) {
        switch (event.kind) {
            case Kind::Arrived:
                queued.insert(event.request);
                arrival_order.push_back(event.request);
                break;
            case Kind::Started:
                queued.erase(event.request);
                peak = std::max(peak, ++generating);
                if (event.waited) {
                    EXPECT_TRUE(slot_freed_for.count(event.request) == 1)
                        << "request " << event.request << " started without a response ending";
                    waiter_start_order.push_back(event.request);
                }
                slot_freed_for.erase(event.request);
                break;
            case Kind::Finished:
                ASSERT_GT(generating, 0U);
                --generating;
                slot_freed_for.insert(queued.begin(), queued.end());
                break;
        }
    }
    EXPECT_EQ(peak, 2U) << "never more responses at once than slots, and both slots used";
    EXPECT_GE(waiter_start_order.size(), 4U) << "the 2 streams beyond the slots waited";
    std::vector<std::uint64_t> waiters_by_arrival;
    for (const std::uint64_t request : arrival_order) {
        if (std::find(waiter_start_order.begin(), waiter_start_order.end(), request) !=
            waiter_start_order.end()) {
            waiters_by_arrival.push_back(request);
        }
    }
    EXPECT_EQ(waiter_start_order, waiters_by_arrival) << "waiters start in arrival order";

    // The client sees the wait in its TTFT: each request beyond the slots waits for about a whole
    // response (0.28 s) before its own 0.1 s TTFT, far more than scheduling noise.
    EXPECT_GT(beyond.ttft.p50, within.ttft.p50 + 100ms);
}

TEST(MockMaxParallel, SlotEventsAreKeptOnlyWhenAsked) {
    mock::MockConfig cfg = slotted_mock(1);
    cfg.record_slot_events = false;
    mock::MockServer server(cfg);
    server.start();
    ASSERT_GT(run_closed_loop(server, 1).succeeded, 0U);
    EXPECT_TRUE(server.slot_events().empty());
}

TEST_F(SweepAgainstFourSlots, WithAnSloTheKneeIsTheLastLevelWithinTheSlots) {
    RunConfig cfg = base();
    cfg.slo.ttft = 150ms;  // 80 ms within the slots; at 8, plus a 0.5 s wait in the queue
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
