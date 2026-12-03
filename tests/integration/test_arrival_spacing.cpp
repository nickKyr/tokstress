#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <span>
#include <vector>

#include "test_helpers.hpp"
#include "tokstress/engine/engine.hpp"
#include "tokstress/report/reporter.hpp"

using namespace tokstress;
using namespace std::chrono_literals;

// Open-loop sends must be spread as planned across workers: no bursts because several workers share
// a clock or start together.

namespace {

class SendTimes final : public report::Reporter {
public:
    void on_finish(const stats::RunSummary& /*summary*/,
                   std::span<const stats::RequestRecord> records) override {
        for (const auto& rec : records) {
            planned.push_back(rec.scheduled);
            sent.push_back(rec.sent);
        }
        std::sort(planned.begin(), planned.end());
        std::sort(sent.begin(), sent.end());
    }
    std::vector<TimePoint> planned;
    std::vector<TimePoint> sent;
};

SendTimes run(LoadMode mode, double rate, unsigned workers, Duration duration) {
    mock::MockConfig mock_cfg;
    mock_cfg.ttft = 5ms;
    mock_cfg.itl = 1ms;
    mock_cfg.output_tokens = 2;
    mock::MockServer server(mock_cfg);
    server.start();
    RunConfig cfg = test::config_for(server);
    cfg.mode = mode;
    cfg.rate_per_s = rate;
    cfg.workers = workers;
    cfg.duration = duration;
    SendTimes times;
    (void)engine::Engine(cfg).run(times);
    return times;
}

std::size_t pairs_closer_than(const std::vector<TimePoint>& times, Duration window) {
    std::size_t count = 0;
    for (std::size_t i = 1; i < times.size(); ++i) {
        count += times[i] - times[i - 1] < window ? 1U : 0U;
    }
    return count;
}

}  // namespace

TEST(ArrivalSpacing, ConstantRateSendsOneRequestPerSlotAcrossWorkers) {
    struct Case {
        double rate;
        unsigned workers;
    };
    for (const auto& [rate, workers] : {Case{50.0, 8}, Case{30.0, 7}, Case{20.0, 1}}) {
        SCOPED_TRACE(testing::Message() << rate << "/s, " << workers << " workers");
        const auto times = run(LoadMode::ConstantRate, rate, workers, 2s);
        const auto gap =
            std::chrono::duration_cast<Duration>(std::chrono::duration<double>(1 / rate));

        ASSERT_EQ(times.planned.size(), static_cast<std::size_t>(rate * 2.0));
        for (std::size_t i = 1; i < times.planned.size(); ++i) {
            const Duration error = times.planned[i] - times.planned[i - 1] - gap;
            ASSERT_LE(std::chrono::abs(error), 1us) << "slot " << i;
        }
        // Actual sends: OS jitter moves them by a few ms, but never two into half a slot - except
        // for the odd scheduling hiccup on a busy machine.
        EXPECT_LE(pairs_closer_than(times.sent, gap / 2), times.sent.size() / 20);
        std::vector<Duration> gaps;
        for (std::size_t i = 1; i < times.sent.size(); ++i) {
            gaps.push_back(times.sent[i] - times.sent[i - 1]);
        }
        std::sort(gaps.begin(), gaps.end());
        EXPECT_NEAR(to_millis(gaps[gaps.size() / 2]), to_millis(gap), 0.1 * to_millis(gap));
    }
}

TEST(ArrivalSpacing, ConstantRateDoesNotBurstAtTheStart) {
    const auto times = run(LoadMode::ConstantRate, 100.0, 8, 500ms);
    ASSERT_GT(times.sent.size(), 10U);
    // With per-worker clocks all 8 workers used to send within the same millisecond.
    const auto in_first_5ms = std::count_if(times.sent.begin(), times.sent.end(), [&](TimePoint t) {
        return t < times.planned.front() + 5ms;
    });
    EXPECT_LE(in_first_5ms, 1);
}

TEST(ArrivalSpacing, PoissonDoesNotBurstAtTheStart) {
    const auto times = run(LoadMode::Poisson, 40.0, 8, 2s);
    ASSERT_GT(times.sent.size(), 40U);
    // Seeded, so the plan is fixed: about 0.8 sends are expected in any 20 ms. A burst of the 8
    // workers would give 8.
    const TimePoint start = times.planned.front();
    const auto near_start = std::count_if(times.sent.begin(), times.sent.end(),
                                          [&](TimePoint t) { return t < start + 20ms; });
    EXPECT_LE(near_start, 4);
}
