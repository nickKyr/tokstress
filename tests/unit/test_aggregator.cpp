#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <map>
#include <vector>

#include "tokstress/stats/aggregator.hpp"

using namespace tokstress;
using namespace tokstress::stats;

namespace {

constexpr TimePoint kT0{};

/// Builds a succeeded record with scheduled=kT0, first_token at +ttft, completed at +e2e, and
/// output_tokens tokens evenly spaced so tpot = (e2e - ttft) / (output_tokens - 1).
RequestRecord make_record(Duration ttft, Duration e2e, std::uint32_t output_tokens,
                          bool warmup = false, bool truncated = false,
                          ErrorKind error = ErrorKind::None) {
    RequestRecord rec;
    rec.scheduled = kT0;
    rec.sent = kT0;
    rec.first_token = kT0 + ttft;
    rec.completed = kT0 + e2e;
    rec.output_tokens = output_tokens;
    rec.content_events = output_tokens;
    rec.warmup = warmup;
    rec.truncated = truncated;
    rec.error = error;
    return rec;
}

}  // namespace

TEST(Aggregator, EmptyInputYieldsZeroedSummary) {
    const auto summary =
        Aggregator::aggregate({}, Histogram{}, Histogram{}, Slo{}, std::chrono::seconds(1));
    EXPECT_EQ(summary.total_requests, 0U);
    EXPECT_EQ(summary.succeeded, 0U);
    EXPECT_FALSE(summary.goodput.has_value()) << "no SLO configured";
    EXPECT_FALSE(summary.mean_prompt_tokens.has_value());
    EXPECT_FALSE(summary.mean_max_output_tokens.has_value());
    EXPECT_DOUBLE_EQ(summary.mean_output_tokens, 0.0);
}

TEST(Aggregator, EmptyInputWithSloYieldsZeroGoodput) {
    Slo slo;
    slo.ttft = std::chrono::milliseconds(100);
    const auto summary =
        Aggregator::aggregate({}, Histogram{}, Histogram{}, slo, std::chrono::seconds(1));
    ASSERT_TRUE(summary.goodput.has_value());
    EXPECT_DOUBLE_EQ(*summary.goodput, 0.0);
}

TEST(Aggregator, ComputesPercentilesFromKnownRecords) {
    std::vector<RequestRecord> records;
    for (int i = 0; i < 100; ++i) {
        records.push_back(
            make_record(std::chrono::milliseconds(50), std::chrono::milliseconds(150), 11));
    }
    const auto summary =
        Aggregator::aggregate(records, Histogram{}, Histogram{}, Slo{}, std::chrono::seconds(10));
    EXPECT_EQ(summary.total_requests, 100U);
    EXPECT_EQ(summary.succeeded, 100U);
    EXPECT_NEAR(tokstress::to_millis(summary.ttft.p50), 50.0, 1.0);
    EXPECT_NEAR(tokstress::to_millis(summary.e2e.p50), 150.0, 1.0);
    // tpot = (150ms - 50ms) / (11 - 1) = 10ms
    EXPECT_NEAR(tokstress::to_millis(summary.tpot.p50), 10.0, 1.0);
    EXPECT_DOUBLE_EQ(summary.requests_per_s, 10.0);
}

TEST(Aggregator, WarmupFailuresAreTalliedApartFromTheStatistics) {
    std::vector<RequestRecord> records;
    for (int i = 0; i < 3; ++i) {
        RequestRecord rec = make_record(std::chrono::milliseconds(10),
                                        std::chrono::milliseconds(20), 0, /*warmup=*/true,
                                        /*truncated=*/false, ErrorKind::HttpError);
        rec.http_status = 404;
        records.push_back(rec);
    }
    records.push_back(make_record(std::chrono::milliseconds(10), std::chrono::milliseconds(20), 0,
                                  /*warmup=*/true, /*truncated=*/false, ErrorKind::Cancelled));
    records.push_back(make_record(std::chrono::milliseconds(10), std::chrono::milliseconds(20), 2,
                                  /*warmup=*/true));
    RequestRecord measured = make_record(std::chrono::milliseconds(10),
                                         std::chrono::milliseconds(20), 0, /*warmup=*/false,
                                         /*truncated=*/false, ErrorKind::HttpError);
    measured.http_status = 500;
    records.push_back(measured);

    const auto summary =
        Aggregator::aggregate(records, Histogram{}, Histogram{}, Slo{}, std::chrono::seconds(1));
    EXPECT_EQ(summary.total_requests, 1U);
    EXPECT_EQ(summary.error_count(), 1U);
    EXPECT_EQ(summary.http_errors_by_status, (std::map<std::uint16_t, std::uint64_t>{{500, 1}}));
    EXPECT_EQ(
        summary.warmup_errors_by_kind,
        (std::map<ErrorKind, std::uint64_t>{{ErrorKind::HttpError, 3}, {ErrorKind::Cancelled, 1}}));
    EXPECT_EQ(summary.warmup_http_errors_by_status,
              (std::map<std::uint16_t, std::uint64_t>{{404, 3}}));
}

TEST(Aggregator, WarmupRecordsExcludedFromEveryStatistic) {
    std::vector<RequestRecord> records;
    // 10 warm-up requests with wildly different (and otherwise SLO-violating) latency, which
    // must not show up anywhere in the summary.
    for (int i = 0; i < 10; ++i) {
        records.push_back(make_record(std::chrono::milliseconds(5000),
                                      std::chrono::milliseconds(9000), 5, /*warmup=*/true));
    }
    for (int i = 0; i < 20; ++i) {
        records.push_back(
            make_record(std::chrono::milliseconds(10), std::chrono::milliseconds(20), 2));
    }
    Slo slo;
    slo.ttft = std::chrono::milliseconds(100);
    const auto summary =
        Aggregator::aggregate(records, Histogram{}, Histogram{}, slo, std::chrono::seconds(20));
    EXPECT_EQ(summary.total_requests, 20U) << "warm-up requests must not be counted at all";
    EXPECT_EQ(summary.succeeded, 20U);
    EXPECT_LT(tokstress::to_millis(summary.ttft.max), 100.0)
        << "a warm-up TTFT of 5000ms must not appear in the max";
    ASSERT_TRUE(summary.goodput.has_value());
    EXPECT_DOUBLE_EQ(*summary.goodput, 1.0) << "all 20 measured requests meet the TTFT SLO";
}

TEST(Aggregator, TruncatedRecordsCountedButExcludedFromLatency) {
    std::vector<RequestRecord> records;
    for (int i = 0; i < 5; ++i) {
        records.push_back(
            make_record(std::chrono::milliseconds(10), std::chrono::milliseconds(20), 2));
    }
    RequestRecord truncated;
    truncated.scheduled = kT0;
    truncated.truncated = true;
    records.push_back(truncated);

    const auto summary =
        Aggregator::aggregate(records, Histogram{}, Histogram{}, Slo{}, std::chrono::seconds(1));
    EXPECT_EQ(summary.total_requests, 6U);
    EXPECT_EQ(summary.truncated, 1U);
    EXPECT_EQ(summary.succeeded, 5U) << "truncated requests do not count as succeeded";
    EXPECT_EQ(summary.ttft.count, 5) << "truncated requests contribute no latency sample";
}

TEST(Aggregator, ErrorsCountedByKindAndExcludedFromGoodput) {
    std::vector<RequestRecord> records;
    records.push_back(make_record(std::chrono::milliseconds(10), std::chrono::milliseconds(20), 2));
    records.push_back(make_record({}, {}, 0, false, false, ErrorKind::HttpError));
    records.push_back(make_record({}, {}, 0, false, false, ErrorKind::HttpError));
    records.push_back(make_record({}, {}, 0, false, false, ErrorKind::ConnectFailed));

    Slo slo;
    slo.e2e = std::chrono::seconds(10);  // generous: every success meets it
    const auto summary =
        Aggregator::aggregate(records, Histogram{}, Histogram{}, slo, std::chrono::seconds(1));
    EXPECT_EQ(summary.total_requests, 4U);
    EXPECT_EQ(summary.succeeded, 1U);
    EXPECT_EQ(summary.errors_by_kind.at(ErrorKind::HttpError), 2U);
    EXPECT_EQ(summary.errors_by_kind.at(ErrorKind::ConnectFailed), 1U);
    EXPECT_EQ(summary.error_count(), 3U);
    EXPECT_DOUBLE_EQ(summary.error_rate(), 0.75);
    ASSERT_TRUE(summary.goodput.has_value());
    EXPECT_DOUBLE_EQ(*summary.goodput, 0.25)
        << "errors never meet the SLO: only the 1 successful request does";
}

TEST(Aggregator, GoodputWithKnownLatencyDistributionAndSlo) {
    // The acceptance-criterion scenario: a known mock latency distribution, an SLO, and an
    // exact expected goodput value.
    std::vector<RequestRecord> records;
    for (int i = 0; i < 70; ++i) {
        records.push_back(
            make_record(std::chrono::milliseconds(40), std::chrono::milliseconds(100), 6));
    }
    for (int i = 0; i < 30; ++i) {
        records.push_back(
            make_record(std::chrono::milliseconds(80), std::chrono::milliseconds(200), 6));
    }
    Slo slo;
    slo.ttft = std::chrono::milliseconds(50);
    const auto summary =
        Aggregator::aggregate(records, Histogram{}, Histogram{}, slo, std::chrono::seconds(10));
    EXPECT_EQ(summary.total_requests, 100U);
    ASSERT_TRUE(summary.goodput.has_value());
    EXPECT_DOUBLE_EQ(*summary.goodput, 0.70)
        << "exactly the 70 fast requests meet the 50ms TTFT SLO";
}

TEST(Aggregator, NoSloConfiguredMeansGoodputNotApplicable) {
    std::vector<RequestRecord> records;
    for (int i = 0; i < 8; ++i) {
        records.push_back(
            make_record(std::chrono::milliseconds(10), std::chrono::milliseconds(20), 2));
    }
    records.push_back(make_record({}, {}, 0, false, false, ErrorKind::HttpError));
    records.push_back(make_record({}, {}, 0, false, false, ErrorKind::HttpError));

    const auto summary =
        Aggregator::aggregate(records, Histogram{}, Histogram{}, Slo{}, std::chrono::seconds(1));
    EXPECT_FALSE(summary.goodput.has_value())
        << "with no SLO, goodput is n/a rather than a vacuous success rate";
    EXPECT_EQ(summary.succeeded, 8U);
}

TEST(Aggregator, TokenMeansOverSucceededRequests) {
    std::vector<RequestRecord> records;
    for (std::uint32_t out : {10U, 30U}) {
        auto rec = make_record(std::chrono::milliseconds(10), std::chrono::milliseconds(20), out);
        rec.prompt_tokens = 100;
        rec.max_output_tokens = 64;
        records.push_back(rec);
    }
    // An error contributes to neither mean.
    auto failed = make_record({}, {}, 0, false, false, ErrorKind::HttpError);
    failed.prompt_tokens = 9999;
    failed.max_output_tokens = 9999;
    records.push_back(failed);

    const auto summary =
        Aggregator::aggregate(records, Histogram{}, Histogram{}, Slo{}, std::chrono::seconds(1));
    ASSERT_TRUE(summary.mean_prompt_tokens.has_value());
    EXPECT_DOUBLE_EQ(*summary.mean_prompt_tokens, 100.0);
    EXPECT_DOUBLE_EQ(summary.mean_output_tokens, 20.0);
    ASSERT_TRUE(summary.mean_max_output_tokens.has_value());
    EXPECT_DOUBLE_EQ(*summary.mean_max_output_tokens, 64.0);
}

TEST(Aggregator, PromptMeanUnavailableWithoutUsage) {
    std::vector<RequestRecord> records;
    auto rec = make_record(std::chrono::milliseconds(10), std::chrono::milliseconds(20), 5);
    rec.tokens_estimated = true;  // no usage: prompt_tokens stays 0
    records.push_back(rec);
    const auto summary =
        Aggregator::aggregate(records, Histogram{}, Histogram{}, Slo{}, std::chrono::seconds(1));
    EXPECT_FALSE(summary.mean_prompt_tokens.has_value());
    EXPECT_FALSE(summary.mean_max_output_tokens.has_value()) << "cap unknown (0) is not averaged";
    EXPECT_DOUBLE_EQ(summary.mean_output_tokens, 5.0);
}

TEST(Aggregator, CountsFinishReasonsReportedAndInferred) {
    std::vector<RequestRecord> records;
    const auto ok = [] {
        auto r = make_record(std::chrono::milliseconds(10), std::chrono::milliseconds(20), 8);
        r.max_output_tokens = 8;
        return r;
    };
    auto reported_stop = ok();
    reported_stop.finish_reason = FinishReason::Stop;
    auto reported_length = ok();
    reported_length.finish_reason = FinishReason::Length;
    auto reported_other = ok();
    reported_other.finish_reason = FinishReason::Other;
    auto inferred_length = ok();  // output == cap, usage authoritative
    auto inferred_stop = ok();
    inferred_stop.output_tokens = 3;
    auto estimated = ok();  // no usage: never inferred
    estimated.tokens_estimated = true;
    auto failed = make_record({}, {}, 0, false, false, ErrorKind::HttpError);
    failed.finish_reason = FinishReason::Length;  // failed requests are not counted at all

    for (const auto& r : {reported_stop, reported_length, reported_other, inferred_length,
                          inferred_stop, estimated, failed}) {
        records.push_back(r);
    }
    const auto summary =
        Aggregator::aggregate(records, Histogram{}, Histogram{}, Slo{}, std::chrono::seconds(1));
    EXPECT_EQ(summary.finished_stop, 2U);
    EXPECT_EQ(summary.finished_length, 2U);
    EXPECT_EQ(summary.finished_other, 1U);
    EXPECT_EQ(summary.finished_unknown, 1U);
}

TEST(Aggregator, MergesCallerSuppliedItlAndScheduleDelayHistograms) {
    Histogram itl;
    itl.record(std::chrono::milliseconds(5).count());
    itl.record(std::chrono::milliseconds(7).count());
    Histogram schedule_delay;
    schedule_delay.record(std::chrono::microseconds(100).count());

    const auto summary =
        Aggregator::aggregate({}, itl, schedule_delay, Slo{}, std::chrono::seconds(1));
    EXPECT_EQ(summary.itl.count, 2);
    EXPECT_EQ(summary.schedule_delay.count, 1);
}

TEST(Aggregator, TokensEstimatedFlagPropagatesWhenAnyRecordIsEstimated) {
    RequestRecord estimated =
        make_record(std::chrono::milliseconds(10), std::chrono::milliseconds(20), 2);
    estimated.tokens_estimated = true;
    RequestRecord exact =
        make_record(std::chrono::milliseconds(10), std::chrono::milliseconds(20), 2);
    const auto summary = Aggregator::aggregate(std::vector{estimated, exact}, Histogram{},
                                               Histogram{}, Slo{}, std::chrono::seconds(1));
    EXPECT_TRUE(summary.tokens_estimated);
}

TEST(Aggregator, ThroughputCountsOnlySuccessesAndErrorsAreBrokenDown) {
    std::vector<RequestRecord> records(
        4, make_record(std::chrono::milliseconds(10), std::chrono::milliseconds(20), 2));
    records[0].retries = 1;
    records[1].error = ErrorKind::HttpError;
    records[1].http_status = 503;
    records[2].error = ErrorKind::HttpError;
    records[2].http_status = 429;
    records[3].error = ErrorKind::IncompleteStream;
    records[3].tokens_estimated = true;
    const auto summary =
        Aggregator::aggregate(records, Histogram{}, Histogram{}, Slo{}, std::chrono::seconds(2));
    EXPECT_DOUBLE_EQ(summary.requests_per_s, 0.5);
    EXPECT_DOUBLE_EQ(summary.attempted_per_s, 2.0);
    EXPECT_EQ(summary.http_errors_by_status.at(503), 1U);
    EXPECT_EQ(summary.http_errors_by_status.at(429), 1U);
    EXPECT_EQ(summary.http_errors_by_status.size(), 2U);
    EXPECT_EQ(summary.retries, 1U);
    EXPECT_FALSE(summary.tokens_estimated) << "only succeeded requests raise the flag";
    EXPECT_EQ(summary.ttft.count, 1U);
}

TEST(Aggregator, ConnectionWaitIsReportedAndExcludedFromScheduleDelay) {
    std::vector<RequestRecord> records(
        2, make_record(std::chrono::milliseconds(80), std::chrono::milliseconds(90), 2));
    for (auto& rec : records) {
        rec.scheduled = kT0 + std::chrono::milliseconds(1);
        rec.sent = kT0 + std::chrono::milliseconds(33);
    }
    records[0].connection_wait = std::chrono::milliseconds(30);
    records[0].connect_turn_wait = std::chrono::milliseconds(10);
    EXPECT_EQ(records[0].schedule_delay(), std::chrono::milliseconds(2));
    EXPECT_EQ(records[1].schedule_delay(), std::chrono::milliseconds(32));
    const auto summary =
        Aggregator::aggregate(records, Histogram{}, Histogram{}, Slo{}, std::chrono::seconds(1));
    EXPECT_NEAR(tokstress::to_millis(summary.connect_turn_wait.max), 10.0, 0.1);
    EXPECT_NEAR(tokstress::to_millis(summary.pool_wait.max), 20.0, 0.1);
    EXPECT_EQ(summary.connection_waits, 1U);
    EXPECT_EQ(summary.connection_wait.count, 2) << "requests that did not wait count as zero";
    EXPECT_NEAR(tokstress::to_millis(summary.connection_wait.max), 30.0, 0.1);
    RequestRecord never_sent;
    never_sent.scheduled = kT0 + std::chrono::milliseconds(1);
    EXPECT_EQ(never_sent.schedule_delay(), Duration::zero());
}

TEST(Aggregator, CachedPromptTokensOverRequestsThatReportThem) {
    std::vector<RequestRecord> records(4);
    for (auto& rec : records) {
        rec.prompt_tokens = 100;
    }
    records[0].cached_prompt_tokens = 0;  // reported, and nothing cached
    records[1].cached_prompt_tokens = 50;
    records[3].cached_prompt_tokens = 100;
    records[3].error = ErrorKind::IncompleteStream;
    const auto summary =
        Aggregator::aggregate(records, Histogram{}, Histogram{}, Slo{}, std::chrono::seconds(1));
    EXPECT_EQ(summary.cache_reported, 2U);
    EXPECT_DOUBLE_EQ(summary.mean_cached_prompt_tokens.value_or(-1), 25.0);
    EXPECT_DOUBLE_EQ(summary.cached_prompt_share.value_or(-1), 0.25);

    const auto none = Aggregator::aggregate(std::span(records).subspan(2, 1), Histogram{},
                                            Histogram{}, Slo{}, std::chrono::seconds(1));
    EXPECT_FALSE(none.mean_cached_prompt_tokens.has_value());
    EXPECT_FALSE(none.cached_prompt_share.has_value());
}

TEST(Aggregator, PrepareWaitsAreSummedButTheBlockedShareIsTheWorstWorkers) {
    using namespace std::chrono_literals;
    PrepareWaits a;
    a.record(5ms);
    a.record(15ms);
    PrepareWaits b;
    b.record(12ms);
    const std::vector<PrepareWaits> workers{a, PrepareWaits{}, b};

    RunSummary summary;
    Aggregator::add_prepare_waits(summary, workers, 1s);
    EXPECT_EQ(summary.prepare_waits.count, 3U);
    EXPECT_EQ(summary.prepare_waits.total, Duration(32ms));
    EXPECT_EQ(summary.prepare_waits.longest, Duration(15ms));
    EXPECT_DOUBLE_EQ(summary.worst_worker_blocked_share, 0.02) << "each worker has its own loop";
    EXPECT_TRUE(summary.waits_for_preparation());

    RunSummary aborted_in_warmup;
    Aggregator::add_prepare_waits(aborted_in_warmup, workers, Duration::zero());
    EXPECT_EQ(aborted_in_warmup.worst_worker_blocked_share, 0.0) << "nothing was measured";
}

TEST(Aggregator, ItlBinsHoldEveryGapInAtMost200Bins) {
    Histogram itl;
    std::int64_t gaps = 0;
    for (std::int64_t ns = 1'000; ns < 300'000'000'000; ns = ns * 11 / 10 + 1) {  // 1 us to 5 min
        itl.record(ns);
        ++gaps;
    }
    const auto summary =
        Aggregator::aggregate({}, itl, Histogram{}, Slo{}, std::chrono::seconds(1));
    ASSERT_FALSE(summary.itl_bins.empty());
    EXPECT_LE(summary.itl_bins.size(), kMaxBins) << "however fine the HdrHistogram's resolution";
    std::uint64_t counted = 0;
    for (const auto& bin : summary.itl_bins) {
        counted += bin.count;
    }
    EXPECT_EQ(counted, static_cast<std::uint64_t>(gaps));
    EXPECT_LE(summary.itl_bins.front().lo_ms, 0.001);
    EXPECT_TRUE(Aggregator::aggregate({}, Histogram{}, Histogram{}, Slo{}, std::chrono::seconds(1))
                    .itl_bins.empty());
}

TEST(Aggregator, WaitsAreZeroWhenNoRequestWaitedAndAddUpPerRequest) {
    using namespace std::chrono_literals;
    // Four requests: three did not wait; one waited 6 ms for a connection, then 4 ms to connect.
    std::vector<RequestRecord> records(4, make_record(10ms, 50ms, 5));
    records[3].connection_wait = 10ms;
    records[3].connect_turn_wait = 4ms;
    const auto s = Aggregator::aggregate(records, Histogram{}, Histogram{}, Slo{}, 1s);
    EXPECT_EQ(s.connection_waits, 1U);
    EXPECT_EQ(s.connection_wait.p50, Duration::zero()) << "not HdrHistogram's 1 ns floor";
    EXPECT_EQ(s.pool_wait.p50, Duration::zero());
    EXPECT_EQ(s.connect_turn_wait.p50, Duration::zero());
    // The means are exact: 10 ms over 4 requests, and its 6 + 4 ms parts.
    EXPECT_EQ(s.connection_wait.mean, Duration(2'500us));
    EXPECT_EQ(s.pool_wait.mean, Duration(1'500us));
    EXPECT_EQ(s.connect_turn_wait.mean, Duration(1ms));
    EXPECT_NEAR(tokstress::to_millis(s.pool_wait.max), 6.0, 0.01);
    EXPECT_NEAR(tokstress::to_millis(s.connect_turn_wait.max), 4.0, 0.01);

    const auto none =
        Aggregator::aggregate(std::vector<RequestRecord>(3, make_record(10ms, 50ms, 5)),
                              Histogram{}, Histogram{}, Slo{}, 1s);
    for (const auto* p : {&none.connection_wait, &none.pool_wait, &none.connect_turn_wait}) {
        EXPECT_EQ(p->count, 3);
        EXPECT_EQ(p->mean, Duration::zero());
        EXPECT_EQ(p->p99, Duration::zero());
        EXPECT_EQ(p->max, Duration::zero());
    }
}
