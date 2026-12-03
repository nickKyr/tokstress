#include <gtest/gtest.h>

#include <algorithm>
#include <functional>
#include <optional>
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

TEST(RunPrecise, TimersFireOnTime) {
    std::vector<Duration> late;
    for (int i = 0; i < 21; ++i) {
        asio::io_context io;
        asio::steady_timer timer(io, 10ms);
        const TimePoint due = timer.expiry();
        std::optional<TimePoint> pending = due;
        timer.async_wait([&](const asio::error_code&) {
            late.push_back(tokstress::now() - due);
            pending.reset();
        });
        run_precise(io, kDefaultSpin, [&] { return pending; });
    }
    ASSERT_EQ(late.size(), 21U);
    std::sort(late.begin(), late.end());
    EXPECT_LT(to_millis(late[late.size() / 2]), 0.5);  // plain timers: ~1 ms late on macOS
}
