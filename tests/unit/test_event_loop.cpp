#include <gtest/gtest.h>

#include <algorithm>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <vector>

#include "tokstress/event_loop.hpp"

using namespace tokstress;
using namespace std::chrono_literals;

TEST(RunPrecise, ReturnsWhenOutOfWork) {
    asio::io_context io;
    int ran = 0;
    asio::post(io, [&] { ++ran; });
    run_precise(io, kDefaultSpin, []() -> std::optional<TimePoint> { return std::nullopt; });
    EXPECT_EQ(ran, 1);
}

TEST(RunPrecise, ReturnsWhenStoppedWhileSpinning) {
    asio::io_context io;
    const auto work = asio::make_work_guard(io);
    asio::post(io, [&] { io.stop(); });
    run_precise(io, 1h, [] { return std::optional(tokstress::now() + 1min); });
    EXPECT_TRUE(io.stopped());
}

TEST(RunPrecise, FiresTimersNeverEarlyWithAndWithoutSpin) {
    for (const Duration spin : {kDefaultSpin, Duration::zero()}) {
        asio::io_context io;
        asio::steady_timer timer(io, 20ms);
        const TimePoint due = timer.expiry();
        std::optional<TimePoint> pending = due;
        TimePoint fired{};
        timer.async_wait([&](const asio::error_code&) {
            fired = tokstress::now();
            pending.reset();
        });
        run_precise(io, spin, [&] { return pending; });
        EXPECT_GE(fired, due);
    }
}

TEST(RunPrecise, ServesOtherHandlersWhileSpinning) {
    asio::io_context io;
    asio::steady_timer timer(io, 20ms);
    std::optional<TimePoint> pending = timer.expiry();
    int other = 0;
    std::function<void()> again = [&] {
        ++other;
        if (pending) {
            asio::post(io, again);
        }
    };
    asio::post(io, again);
    timer.async_wait([&](const asio::error_code&) { pending.reset(); });
    run_precise(io, 1s, [&] { return pending; });  // spins the whole time
    EXPECT_GT(other, 10);
}

// Behaviour only, with a wide bound: shared CI runners and instrumented builds are not timing
// tests. The 0.5 ms precision is checked by
// AccuracyIntegration.PreciseTimersFireWithinHalfAMillisecond in the Release accuracy job.
TEST(RunPrecise, TimersFireInOrderNeverEarlyAndRoughlyOnTime) {
    constexpr int kTimers = 21;
    asio::io_context io;
    const TimePoint start = tokstress::now();
    std::vector<std::unique_ptr<asio::steady_timer>> timers;
    std::multiset<TimePoint> pending;
    std::vector<int> order;
    std::vector<Duration> late;
    // Created out of order (7 and 21 are coprime), due 1 ms apart from 10 ms on.
    for (int i = 0; i < kTimers; ++i) {
        const int k = (i * 7) % kTimers;
        const TimePoint due = start + 10ms + k * 1ms;
        auto& timer = *timers.emplace_back(std::make_unique<asio::steady_timer>(io, due));
        pending.insert(due);
        timer.async_wait([&, k, due](const asio::error_code& ec) {
            ASSERT_FALSE(ec);
            const TimePoint fired = tokstress::now();
            EXPECT_GE(fired, due) << "timer " << k << " fired early";
            order.push_back(k);
            late.push_back(fired - due);
            pending.erase(pending.find(due));
        });
    }
    run_precise(io, kDefaultSpin, [&]() -> std::optional<TimePoint> {
        return pending.empty() ? std::nullopt : std::optional(*pending.begin());
    });

    ASSERT_EQ(order.size(), static_cast<std::size_t>(kTimers));
    EXPECT_TRUE(std::is_sorted(order.begin(), order.end())) << "fired out of deadline order";
    std::sort(late.begin(), late.end());
    EXPECT_LT(to_millis(late[late.size() / 2]), 5.0);
}
