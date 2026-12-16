#include <gtest/gtest.h>

#include <cstdint>
#include <string>

#include "tokstress/engine/run_control.hpp"

using namespace tokstress;
using namespace std::chrono_literals;
using tokstress::engine::RunControl;

namespace {

const TimePoint kT0 = TimePoint{} + 1000s;

/// Fails one request every `gap` until it trips; returns when, relative to the start.
Duration time_to_abort(Duration gap, Duration abort_after) {
    RunControl control(abort_after);
    control.start(kT0, TimePoint::max());
    TimePoint t = kT0;
    while (!control.aborted() && t < kT0 + 600s) {
        t += gap;
        control.on_result(ErrorKind::ConnectFailed, t);
    }
    return control.aborted() ? control.abort_time() - kT0 : Duration::max();
}

}  // namespace

TEST(RunControl, TimeToAbortByRate) {
    EXPECT_EQ(time_to_abort(1ms, 10s), 10s);
    EXPECT_EQ(time_to_abort(500ms, 10s), 10s);
    EXPECT_EQ(time_to_abort(10s, 10s), 30s) << "0.1 req/s: the third failure";
    EXPECT_EQ(time_to_abort(100s, 10s), 300s) << "any rate aborts in the end";
}

TEST(RunControl, ReasonSaysWhatWasMissing) {
    RunControl control(10s);
    control.start(kT0, TimePoint::max());
    for (int i = 0; i < 4; ++i) {
        control.on_result(ErrorKind::ConnectFailed, kT0 + i * 4s);
    }
    ASSERT_TRUE(control.aborted());
    EXPECT_EQ(control.abort_reason(),
              "no token and no successful request for 10 s, and 4 requests failed since (last: "
              "connect_failed, see --abort-after)");
}

TEST(RunControl, ASuccessOrATokenRestartsBothConditions) {
    for (const bool token : {false, true}) {
        SCOPED_TRACE(token);
        RunControl control(10s);
        control.start(kT0, TimePoint::max());
        for (int ms = 1; ms <= 9'000; ++ms) {
            control.on_result(ErrorKind::HttpError, kT0 + std::chrono::milliseconds(ms));
        }
        if (token) {
            control.on_token(kT0 + 9s);
        } else {
            control.on_result(ErrorKind::None, kT0 + 9s);
        }
        control.on_result(ErrorKind::HttpError, kT0 + 18'999ms);
        EXPECT_FALSE(control.aborted());
        control.on_result(ErrorKind::HttpError, kT0 + 19s);
        EXPECT_FALSE(control.aborted()) << "time is up, but only 2 failures since";
        control.on_result(ErrorKind::HttpError, kT0 + 19s);
        EXPECT_TRUE(control.aborted());
    }
}

TEST(RunControl, FailuresJustBeforeASignOfLifeNeverCount) {
    // The second token is too close to the first to move the clock, but must reset the count.
    RunControl control(10s);
    control.start(kT0, TimePoint::max());
    control.on_token(kT0 + 1s);
    for (int i = 0; i < 100; ++i) {
        control.on_result(ErrorKind::HttpError, kT0 + 1s + 100us);
    }
    control.on_token(kT0 + 1s + 200us);
    control.on_result(ErrorKind::HttpError, kT0 + 60s);
    control.on_result(ErrorKind::HttpError, kT0 + 60s);
    EXPECT_FALSE(control.aborted());
}

TEST(RunControl, SteadyTokensPreventAnAbortWithoutAnySuccess) {
    RunControl control(10s);
    control.start(kT0, TimePoint::max());
    for (int s = 1; s < 300; ++s) {
        if (s % 9 == 0) {
            control.on_token(kT0 + s * 1s);
        }
        for (int i = 0; i < 20; ++i) {
            control.on_result(ErrorKind::HttpError, kT0 + s * 1s);
        }
    }
    EXPECT_FALSE(control.aborted());
}

TEST(RunControl, FewerThanThreeFailuresNeverAbort) {
    RunControl control(10s);
    control.start(kT0, TimePoint::max());
    control.on_result(ErrorKind::TtftTimeout, kT0 + 30s);
    control.on_result(ErrorKind::TtftTimeout, kT0 + 60s);
    EXPECT_FALSE(control.aborted());
}

TEST(RunControl, StaysAbortedWithTheFirstReason) {
    RunControl control(1500ms);
    control.start(kT0, TimePoint::max());
    for (int i = 0; i < 3; ++i) {
        control.on_result(ErrorKind::TtftTimeout, kT0 + 2s);
    }
    control.on_result(ErrorKind::None, kT0 + 3s);
    for (int i = 0; i < 3; ++i) {
        control.on_result(ErrorKind::HttpError, kT0 + 9s);
    }
    ASSERT_TRUE(control.aborted());
    EXPECT_EQ(control.abort_time(), kT0 + 2s);
    EXPECT_NE(control.abort_reason().find("for 1500 ms, and 3 requests failed since (last: "
                                          "ttft_timeout"),
              std::string::npos)
        << control.abort_reason();
}

TEST(RunControl, ZeroDisablesIt) {
    RunControl control(0s);
    control.start(kT0, TimePoint::max());
    for (int i = 0; i < 1000; ++i) {
        control.on_result(ErrorKind::ConnectFailed, kT0 + i * 1s);
    }
    EXPECT_FALSE(control.aborted());
}

TEST(RunControl, FailuresWhileDrainingDoNotAbort) {
    RunControl control(10s);
    control.start(kT0, kT0 + 30s);
    for (int i = 0; i < 100; ++i) {
        control.on_result(ErrorKind::TtftTimeout, kT0 + 60s);
    }
    EXPECT_FALSE(control.aborted());
}

namespace {

/// A limit of `bytes`, with the rest of its message filled in.
engine::PromptLimit prompt_limit(std::uint64_t bytes) {
    engine::PromptLimit limit;
    limit.bytes = bytes;
    limit.available = std::uint64_t{16} << 30U;
    limit.certain = std::uint64_t{1} << 29U;
    limit.load = "--rate 50";
    limit.lower = "lower --rate";
    return limit;
}

}  // namespace

TEST(RunControlPromptLimit, RequestsThatEndGiveTheirBytesBack) {
    RunControl control(10s, prompt_limit(1000));
    control.start(kT0, TimePoint::max());
    control.add_prompt(400, kT0);
    control.add_prompt(600, kT0);
    EXPECT_EQ(control.prompt_bytes_in_flight(), 1000U);
    control.remove_prompt(400);
    control.remove_prompt(600);
    EXPECT_EQ(control.prompt_bytes_in_flight(), 0U);
    EXPECT_FALSE(control.aborted());
}

TEST(RunControlPromptLimit, TripsJustAboveTheLimitAndNotAtIt) {
    RunControl control(10s, prompt_limit(1000));
    control.start(kT0, TimePoint::max());
    control.add_prompt(1000, kT0 + 1s);
    EXPECT_FALSE(control.aborted()) << "at the limit is not above it";
    control.add_prompt(1, kT0 + 2s);
    ASSERT_TRUE(control.aborted());
    EXPECT_EQ(control.abort_time(), kT0 + 2s);
}

TEST(RunControlPromptLimit, NoLimitNeverTripsAndCountsNothing) {
    RunControl control(10s);
    control.start(kT0, TimePoint::max());
    control.add_prompt(std::uint64_t{1} << 62U, kT0);
    EXPECT_FALSE(control.aborted());
    EXPECT_EQ(control.prompt_bytes_in_flight(), 0U);
    control.remove_prompt(std::uint64_t{1} << 62U);
    EXPECT_EQ(control.prompt_bytes_in_flight(), 0U) << "no wrap below zero either";
}

TEST(RunControlPromptLimit, TheReasonNamesTheRequestsTheBytesAndThatTheServerFellBehind) {
    RunControl control(10s, prompt_limit(std::uint64_t{7} << 30U));
    control.start(kT0, TimePoint::max());
    for (int i = 0; i < 4; ++i) {
        control.add_prompt(std::uint64_t{2} << 30U, kT0);
    }
    ASSERT_TRUE(control.aborted());
    EXPECT_EQ(control.abort_reason(),
              "4 requests in flight held 8.0 GiB of prompts, above the 7.0 GiB limit (half of the "
              "16.0 GiB available, less 0.5 GiB for the prompts the run holds anyway): the server "
              "fell behind --rate 50; lower --rate");
}

TEST(RunControlPromptLimit, TheFirstCauseWins) {
    {
        SCOPED_TRACE("memory first");
        RunControl control(1s, prompt_limit(10));
        control.start(kT0, TimePoint::max());
        control.add_prompt(11, kT0 + 1s);
        for (int i = 0; i < 4; ++i) {
            control.on_result(ErrorKind::ConnectFailed, kT0 + 10s);
        }
        EXPECT_EQ(control.abort_time(), kT0 + 1s);
        EXPECT_NE(control.abort_reason().find("requests in flight held"), std::string::npos);
    }
    {
        SCOPED_TRACE("--abort-after first");
        RunControl control(1s, prompt_limit(10));
        control.start(kT0, TimePoint::max());
        for (int i = 0; i < 4; ++i) {
            control.on_result(ErrorKind::ConnectFailed, kT0 + 10s);
        }
        control.add_prompt(11, kT0 + 11s);
        EXPECT_EQ(control.abort_time(), kT0 + 10s);
        EXPECT_NE(control.abort_reason().find("--abort-after"), std::string::npos);
    }
}

TEST(RunControlPromptLimit, TripsAfterThePlannedEndToo) {
    // The planned end does not switch it off, unlike --abort-after for failures while draining.
    RunControl control(10s, prompt_limit(10));
    control.start(kT0, kT0 + 1s);
    control.add_prompt(11, kT0 + 2s);
    EXPECT_TRUE(control.aborted());
}
