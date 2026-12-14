#include <gtest/gtest.h>

#include <vector>

#include "exact_overhead.hpp"
#include "tokstress/stats/record.hpp"
#include "tokstress/stats/summary.hpp"

using namespace tokstress;
using namespace std::chrono_literals;
using tokstress::test::exact_overhead;
using tokstress::test::median;
using tokstress::test::RecordingReporter;

namespace {

const TimePoint kStart = TimePoint{} + 100s;

/// A successful request with the given TTFT and, from the first token on, `tokens - 1` gaps of
/// `gap` (so tpot() == gap when tokens >= 2).
stats::RequestRecord request(Duration ttft, std::uint32_t tokens = 5, Duration gap = 10ms) {
    stats::RequestRecord r;
    r.scheduled = kStart;
    r.sent = kStart;
    r.first_token = kStart + ttft;
    r.completed = r.first_token + gap * (tokens > 0 ? tokens - 1 : 0);
    r.output_tokens = tokens;
    r.content_events = tokens;
    return r;
}

}  // namespace

TEST(ExactOverhead, MedianOfAnOddCountIsTheMiddleValue) {
    std::vector<Duration> values{5us, 1us, 3us};
    EXPECT_EQ(median(values), Duration(3us));
}

TEST(ExactOverhead, MedianOfAnEvenCountIsTheMeanOfTheTwoMiddleValues) {
    std::vector<Duration> values{4us, 1us, 2us, 10us};
    EXPECT_EQ(median(values), Duration(3us));
    std::vector<Duration> odd_sum{1ns, 2ns};
    EXPECT_EQ(median(odd_sum), Duration(1ns)) << "rounds towards the lower value, in whole ns";
}

TEST(ExactOverhead, NoValuesGiveNoMedian) {
    std::vector<Duration> values;
    EXPECT_FALSE(median(values).has_value());
}

TEST(ExactOverhead, IsExactBelowTheHistogramResolution) {
    // At 500 ms the summary's histogram moves in 0.262 ms steps; these differ by microseconds.
    const std::vector<stats::RequestRecord> records{request(500ms + 170us), request(500ms + 171us),
                                                    request(500ms + 175us)};
    const auto out = exact_overhead(records, 500ms, 10ms);
    ASSERT_TRUE(out.ttft.has_value());
    EXPECT_EQ(*out.ttft, Duration(171us));
    EXPECT_EQ(out.ttft_samples, 3U);
    ASSERT_TRUE(out.tpot.has_value());
    EXPECT_EQ(*out.tpot, Duration::zero());
    EXPECT_EQ(out.tpot_samples, 3U);
}

TEST(ExactOverhead, FasterThanConfiguredGivesANegativeOverhead) {
    const std::vector<stats::RequestRecord> records{request(49ms, 5, 9ms)};
    const auto out = exact_overhead(records, 50ms, 10ms);
    EXPECT_EQ(out.ttft, Duration(-1ms));
    EXPECT_EQ(out.tpot, Duration(-1ms));
}

TEST(ExactOverhead, CountsOnlyMeasuredRequestsThatHaveTheValue) {
    std::vector<stats::RequestRecord> records{request(50ms + 100us)};
    auto warmup = request(80ms);
    warmup.warmup = true;
    auto failed = request(80ms);
    failed.error = ErrorKind::MidStreamDisconnect;
    auto truncated = request(80ms);
    truncated.truncated = true;
    auto no_tokens = request(80ms, 0);
    for (const auto& r : {warmup, failed, truncated, no_tokens}) {
        records.push_back(r);
    }
    const auto out = exact_overhead(records, 50ms, 10ms);
    EXPECT_EQ(out.ttft, Duration(100us));
    EXPECT_EQ(out.ttft_samples, 1U);
    EXPECT_EQ(out.tpot_samples, 1U);
}

TEST(ExactOverhead, TpotNeedsTwoOrMoreOutputTokens) {
    const std::vector<stats::RequestRecord> records{request(50ms, 1), request(51ms, 1)};
    const auto out = exact_overhead(records, 50ms, 10ms);
    EXPECT_EQ(out.ttft_samples, 2U);
    EXPECT_EQ(out.tpot_samples, 0U);
    EXPECT_FALSE(out.tpot.has_value());
}

TEST(ExactOverhead, NoRequestsGiveNoValues) {
    const auto out = exact_overhead({}, 50ms, 10ms);
    EXPECT_FALSE(out.ttft.has_value());
    EXPECT_FALSE(out.tpot.has_value());
    EXPECT_EQ(out.ttft_samples, 0U);
}

TEST(RecordingReporter, KeepsEveryRecordItIsGiven) {
    RecordingReporter reporter;
    EXPECT_TRUE(reporter.records().empty());
    const std::vector<stats::RequestRecord> records{request(50ms), request(60ms)};
    report::Reporter& base = reporter;
    base.on_finish(stats::RunSummary{}, records);
    ASSERT_EQ(reporter.records().size(), 2U);
    EXPECT_EQ(reporter.records()[1].first_token, kStart + 60ms);
}
