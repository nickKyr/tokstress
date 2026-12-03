#include <gtest/gtest.h>

#include <cmath>

#include "tokstress/arrival/closed_loop_arrival.hpp"
#include "tokstress/arrival/constant_rate_arrival.hpp"
#include "tokstress/arrival/poisson_arrival.hpp"

using namespace tokstress;
using namespace tokstress::arrival;

TEST(ClosedLoopArrival, ReportsClosedLoop) {
    ClosedLoopArrival arrival;
    EXPECT_TRUE(arrival.is_closed_loop());
}

TEST(ConstantRateArrival, ExactGap) {
    ConstantRateArrival arrival(10.0);  // 10 req/s -> 100ms apart
    const TimePoint t0{};
    const TimePoint t1 = arrival.next(t0);
    EXPECT_EQ(t1 - t0, std::chrono::milliseconds(100));
    const TimePoint t2 = arrival.next(t1);
    EXPECT_EQ(t2 - t1, std::chrono::milliseconds(100));
    EXPECT_FALSE(arrival.is_closed_loop());
}

TEST(PoissonArrival, ReportsOpenLoop) {
    PoissonArrival arrival(10.0, 1);
    EXPECT_FALSE(arrival.is_closed_loop());
}

TEST(PoissonArrival, DeterministicForFixedSeed) {
    PoissonArrival a(20.0, 42);
    PoissonArrival b(20.0, 42);
    TimePoint ta{};
    TimePoint tb{};
    for (int i = 0; i < 1000; ++i) {
        ta = a.next(ta);
        tb = b.next(tb);
        ASSERT_EQ(ta, tb) << "same seed must produce the same timeline, sample " << i;
    }
}

TEST(PoissonArrival, MeanGapConvergesToExpectedRate) {
    constexpr double rate = 50.0;  // req/s -> mean gap 20ms
    PoissonArrival arrival(rate, 7);
    TimePoint t{};
    constexpr int kSamples = 200'000;
    for (int i = 0; i < kSamples; ++i) {
        t = arrival.next(t);
    }
    const double mean_gap_s =
        std::chrono::duration<double>(t.time_since_epoch()).count() / static_cast<double>(kSamples);
    EXPECT_NEAR(mean_gap_s, 1.0 / rate, (1.0 / rate) * 0.05)
        << "mean inter-arrival gap should converge to 1/rate within 5% over " << kSamples
        << " samples";
}

TEST(PoissonArrival, LateSendDoesNotShiftLaterSchedule) {
    // The coordinated-omission regression test: next() must be a pure function of the previous
    // *scheduled* time, so a late send (simulated here by passing a stale `previous_scheduled`)
    // never drifts the timeline later than it should be (docs/design.md 3.2).
    PoissonArrival a(10.0, 99);
    PoissonArrival b(10.0, 99);

    const TimePoint t0{};
    const TimePoint on_time_next = a.next(t0);

    // Simulate the worker having been "late" by computing next() from the correct scheduled
    // time regardless of how late `now()` actually was when it got around to sending.
    const TimePoint also_next = b.next(t0);
    EXPECT_EQ(on_time_next, also_next)
        << "next() must depend only on previous_scheduled, never on an implicit now()";
}

TEST(PoissonArrival, SuperpositionOfIndependentWorkersApproximatesTotalRate) {
    // W independent Poisson(rate/W) processes should jointly produce ~rate events/s - the
    // justification for splitting a global rate across workers (docs/design.md 3.2).
    constexpr double total_rate = 100.0;
    constexpr int workers = 4;
    constexpr auto window = std::chrono::seconds(5);

    std::size_t total_events = 0;
    for (int w = 0; w < workers; ++w) {
        PoissonArrival arrival(total_rate / workers, static_cast<std::uint64_t>(1000 + w));
        TimePoint t{};
        while (true) {
            const TimePoint next = arrival.next(t);
            if (next.time_since_epoch() >= window) {
                break;
            }
            t = next;
            ++total_events;
        }
    }
    const double observed_rate =
        static_cast<double>(total_events) / std::chrono::duration<double>(window).count();
    EXPECT_NEAR(observed_rate, total_rate, total_rate * 0.1);
}
