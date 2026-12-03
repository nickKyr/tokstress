#include <gtest/gtest.h>

#include "tokstress/engine/run_control.hpp"

using namespace tokstress;
using tokstress::engine::RunControl;

TEST(RunControl, TripsExactlyAtTheLimit) {
    RunControl control(3);
    control.on_result(ErrorKind::ConnectFailed);
    control.on_result(ErrorKind::ConnectFailed);
    EXPECT_FALSE(control.aborted());
    control.on_result(ErrorKind::HttpError);
    ASSERT_TRUE(control.aborted());
    EXPECT_NE(control.abort_reason().find("3 consecutive errors (last: http_error"),
              std::string::npos)
        << control.abort_reason();
    EXPECT_GT(control.abort_time(), TimePoint{});
}

TEST(RunControl, SuccessResetsTheStreak) {
    RunControl control(2);
    for (int i = 0; i < 10; ++i) {
        control.on_result(ErrorKind::HttpError);
        control.on_result(ErrorKind::None);
    }
    EXPECT_FALSE(control.aborted());
}

TEST(RunControl, StaysAbortedWithTheFirstReason) {
    RunControl control(1);
    control.on_result(ErrorKind::TtftTimeout);
    control.on_result(ErrorKind::None);
    control.on_result(ErrorKind::HttpError);
    ASSERT_TRUE(control.aborted());
    EXPECT_NE(control.abort_reason().find("ttft_timeout"), std::string::npos);
}

TEST(RunControl, ZeroDisablesTheLimit) {
    RunControl control(0);
    for (int i = 0; i < 1000; ++i) {
        control.on_result(ErrorKind::ConnectFailed);
    }
    EXPECT_FALSE(control.aborted());
}
