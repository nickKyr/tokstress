#include <gtest/gtest.h>

#include "tokstress/report/progress_reporter.hpp"
#include "tokstress/report/stdout_table_reporter.hpp"

using namespace tokstress;
using namespace tokstress::stats;
using namespace tokstress::report;

// StdoutTableReporter and ProgressReporter write to stdout/stderr rather than a file, so there
// is nothing to parse back; these tests exist to exercise every branch (error breakdown lines,
// tokens_estimated suffix, progress enabled/disabled) without crashing or throwing.
// The only two reporters not already covered via file output in test_reporters.cpp.

TEST(StdoutTableReporter, OnFinishWithNoErrorsDoesNotThrow) {
    StdoutTableReporter reporter;
    RunSummary summary;
    summary.total_requests = 10;
    summary.succeeded = 10;
    summary.goodput = 1.0;
    EXPECT_NO_THROW(reporter.on_finish(summary, {}));
}

TEST(StdoutTableReporter, OnFinishWithErrorsAndEstimatedTokensDoesNotThrow) {
    StdoutTableReporter reporter;
    RunSummary summary;
    summary.total_requests = 10;
    summary.succeeded = 7;
    summary.errors_by_kind[ErrorKind::HttpError] = 2;
    summary.errors_by_kind[ErrorKind::ConnectFailed] = 1;
    summary.tokens_estimated = true;
    summary.goodput = 0.7;
    EXPECT_NO_THROW(reporter.on_finish(summary, {}));
}

TEST(ProgressReporter, DisabledWhenNoProgressRequested) {
    ProgressReporter reporter;
    RunConfig cfg;
    cfg.progress = false;
    reporter.on_run_start(cfg);
    ProgressSnapshot snap;
    EXPECT_NO_THROW(reporter.on_progress(snap));
    EXPECT_NO_THROW(reporter.on_finish(RunSummary{}, {}));
}

TEST(ProgressReporter, EnabledButNotATtyStillDoesNotThrow) {
    // In the test runner, stdout is typically not a TTY, so this also exercises the "enabled
    // but isatty() is false" path deterministically.
    ProgressReporter reporter;
    RunConfig cfg;
    cfg.progress = true;
    reporter.on_run_start(cfg);
    ProgressSnapshot snap;
    snap.started = 5;
    snap.completed = 3;
    snap.errors = 1;
    snap.output_tokens = 42;
    snap.elapsed_s = 1.5;
    snap.total_s = 10.0;
    EXPECT_NO_THROW(reporter.on_progress(snap));
    EXPECT_NO_THROW(reporter.on_finish(RunSummary{}, {}));
}

// --- format_summary: the content of the stdout table -----------------------------------------

TEST(FormatSummary, GoodputNotApplicableWithoutSlo) {
    RunSummary summary;
    summary.total_requests = 10;
    summary.succeeded = 10;
    const std::string out = format_summary(summary);
    EXPECT_NE(out.find("goodput: n/a (no SLOs set)"), std::string::npos) << out;
    EXPECT_EQ(out.find("100.00%"), std::string::npos) << out;
}

TEST(FormatSummary, GoodputPercentWithSlo) {
    RunSummary summary;
    summary.goodput = 0.7;
    EXPECT_NE(format_summary(summary).find("goodput: 70.00%"), std::string::npos);
}

TEST(FormatSummary, TokenMeansAndFinishBreakdown) {
    RunSummary summary;
    summary.mean_prompt_tokens = 512.0;
    summary.mean_output_tokens = 37.25;
    summary.mean_max_output_tokens = 256.0;
    summary.finished_stop = 97;
    summary.finished_length = 3;
    const std::string out = format_summary(summary);
    EXPECT_NE(out.find("tokens/request: input mean=512.0, output mean=37.2 (max_tokens "
                       "mean=256.0)"),
              std::string::npos)
        << out;
    EXPECT_NE(out.find("finish: 3 hit length limit, 97 stopped early\n"), std::string::npos) << out;
}

TEST(FormatSummary, UnknownPromptOtherAndUnknownFinishShown) {
    RunSummary summary;
    summary.mean_output_tokens = 4.0;
    summary.tokens_estimated = true;
    summary.finished_other = 2;
    summary.finished_unknown = 5;
    const std::string out = format_summary(summary);
    EXPECT_NE(out.find("input mean=n/a (no usage), output mean=4.0 (est.)\n"), std::string::npos)
        << out;
    EXPECT_NE(out.find(", 2 other, 5 unknown (no finish_reason or usage)"), std::string::npos)
        << out;
}

TEST(FormatSummary, EmptyLatencyRowsPrintNotApplicable) {
    RunSummary summary;
    summary.e2e.count = 1;
    const std::string out = format_summary(summary);
    EXPECT_NE(out.find("  ttft            n/a  (n=0)\n"), std::string::npos) << out;
    EXPECT_EQ(out.find("  e2e             n/a"), std::string::npos) << out;
}

TEST(FormatSummary, HttpErrorsBrokenDownByStatus) {
    RunSummary summary;
    summary.errors_by_kind[ErrorKind::HttpError] = 18;
    summary.http_errors_by_status = {{429, 2}, {503, 16}};
    const std::string out = format_summary(summary);
    EXPECT_NE(out.find("  - http_error: 18\n      429: 2\n      503: 16\n"), std::string::npos)
        << out;
}

TEST(FormatSummary, SuccessfulAndAttemptedThroughputRetriesAndAbort) {
    RunSummary summary;
    EXPECT_EQ(format_summary(summary).find("retries:"), std::string::npos);
    EXPECT_EQ(format_summary(summary).find("ABORTED"), std::string::npos);
    summary.requests_per_s = 2.4;
    summary.attempted_per_s = 172.1;
    summary.retries = 40;
    summary.abort_reason = "too many errors";
    const std::string out = format_summary(summary);
    EXPECT_NE(out.find("throughput: 2.40 req/s"), std::string::npos) << out;
    EXPECT_NE(out.find("(attempted: 172.10 req/s)"), std::string::npos) << out;
    EXPECT_NE(out.find("retries: 40"), std::string::npos) << out;
    EXPECT_NE(out.find("ABORTED: too many errors; results are partial"), std::string::npos) << out;
}

TEST(FormatSummary, ClientSaturatedWarningSuggestsPreciseTimersOnMacOsUnlessOn) {
    RunSummary summary;
    summary.schedule_delay.count = 10;
    summary.schedule_delay.p50 = std::chrono::milliseconds(1);
    EXPECT_EQ(format_summary(summary, Platform::MacOs).find("client saturated"), std::string::npos)
        << "1 ms exactly is still fine";
    summary.schedule_delay.p50 = std::chrono::microseconds(1500);
    const std::string off = format_summary(summary, Platform::MacOs);
    EXPECT_NE(off.find("WARNING: client saturated: requests were sent 1.50 ms late"),
              std::string::npos)
        << off;
    EXPECT_NE(off.find("Use more --workers or a lower --rate, or --precise-timers if the client "
                       "is mostly idle (macOS timers wake ~1 ms late)."),
              std::string::npos)
        << off;
    summary.precise_timers = true;
    const std::string on = format_summary(summary, Platform::MacOs);
    EXPECT_NE(on.find("client saturated"), std::string::npos);
    EXPECT_EQ(on.find("--precise-timers"), std::string::npos) << on;
    EXPECT_NE(on.find("or stop other processes competing for the CPU."), std::string::npos) << on;
    summary.schedule_delay.count = 0;
    EXPECT_FALSE(summary.client_saturated()) << "no samples";
}

TEST(FormatSummary, ClientSaturatedWarningNeverSuggestsPreciseTimersOnLinux) {
    // Linux timers are already punctual: the remedies are more workers, a lower rate or a less
    // busy machine.
    RunSummary summary;
    summary.schedule_delay.count = 10;
    summary.schedule_delay.p50 = std::chrono::microseconds(1500);
    for (const bool precise : {false, true}) {
        summary.precise_timers = precise;
        const std::string out = format_summary(summary, Platform::Linux);
        EXPECT_NE(out.find("WARNING: client saturated"), std::string::npos) << out;
        EXPECT_EQ(out.find("--precise-timers"), std::string::npos) << out;
        EXPECT_NE(out.find("Use more --workers or a lower --rate, or stop other processes "
                           "competing for the CPU."),
                  std::string::npos)
            << out;
    }
}

TEST(FormatSummary, ClientSaturatedWarningCoversWaitingToConnect) {
    RunSummary summary;
    summary.succeeded = 10;
    summary.connect_turn_wait.count = 10;
    summary.connect_turn_wait.p50 = std::chrono::milliseconds(1);
    EXPECT_FALSE(summary.client_saturated()) << "1 ms exactly is still fine";
    summary.connect_turn_wait.p50 = std::chrono::microseconds(2500);
    EXPECT_TRUE(summary.client_saturated());
    const std::string out = format_summary(summary);
    EXPECT_NE(out.find("WARNING: client saturated: requests waited 2.50 ms for their turn"),
              std::string::npos)
        << out;
    EXPECT_EQ(out.find("were sent"), std::string::npos) << "not the schedule_delay warning";
    summary.succeeded = 0;
    EXPECT_FALSE(summary.client_saturated()) << "nothing succeeded: blame the server";
}

TEST(FormatSummary, ClientSaturatedWarningCoversWaitingForPreparation) {
    RunSummary summary;
    summary.prepare_waits = {.count = 206,
                             .total = std::chrono::milliseconds(603),
                             .longest = std::chrono::microseconds(5370)};
    summary.worst_worker_blocked_share = RunSummary::kMaxBlockedShare;
    EXPECT_FALSE(summary.client_saturated()) << "1% exactly is still fine";
    EXPECT_EQ(format_summary(summary).find("WARNING"), std::string::npos);
    summary.worst_worker_blocked_share = 0.121;
    EXPECT_TRUE(summary.client_saturated());
    const std::string out = format_summary(summary);
    EXPECT_NE(out.find("WARNING: client saturated: request preparation blocked a worker for 12.1% "
                       "of the run (206 requests were not ready in time, the longest wait was 5.37 "
                       "ms), which also delays the tokens of its other streams. Use more --workers "
                       "or shorter prompts."),
              std::string::npos)
        << out;
    EXPECT_EQ(out.find("were sent"), std::string::npos) << "not the schedule_delay warning";
    summary.prepare_waits.count = 1;
    EXPECT_NE(format_summary(summary).find("(1 request was not ready"), std::string::npos);
}

TEST(FormatSummary, SeveralSaturationCausesShareOneWarningWithEachRemedyOnce) {
    RunSummary summary;
    summary.succeeded = 10;
    summary.schedule_delay.count = 10;
    summary.schedule_delay.p50 = std::chrono::microseconds(1500);
    summary.worst_worker_blocked_share = 0.121;
    const std::string out = format_summary(summary, Platform::MacOs);
    EXPECT_NE(out.find("WARNING: client saturated, which is included in the latencies above. "
                       "Causes: late sends (schedule delay p50 1.50 ms), request preparation (a "
                       "worker blocked for 12.1% of the run). Try: more --workers, a lower --rate, "
                       "shorter prompts, fewer other processes competing for the CPU.\n"),
              std::string::npos)
        << out;
    EXPECT_EQ(out.find("--workers"), out.rfind("--workers")) << "once: " << out;
    EXPECT_EQ(out.find("WARNING"), out.rfind("WARNING")) << "one warning, not one per cause";
    EXPECT_EQ(out.find("--precise-timers"), std::string::npos) << "preparation explains it";

    // Without preparation, late sends on macOS may be timer slack.
    summary.worst_worker_blocked_share = 0.0;
    summary.connect_turn_wait.count = 10;
    summary.connect_turn_wait.p50 = std::chrono::milliseconds(2);
    const std::string late_and_connect = format_summary(summary, Platform::MacOs);
    EXPECT_NE(late_and_connect.find(
                  "Causes: late sends (schedule delay p50 1.50 ms), waiting to connect (p50 2.00 "
                  "ms for a turn). Try: more --workers, --precise-timers if the client is mostly "
                  "idle (macOS timers wake ~1 ms late), a lower --rate, a higher "
                  "--connect-concurrency.\n"),
              std::string::npos)
        << late_and_connect;
    EXPECT_EQ(format_summary(summary, Platform::Linux).find("--precise-timers"), std::string::npos);

    // Waiting to connect asks for a lower load of its own, not only through late sends.
    summary.schedule_delay.count = 0;
    summary.worst_worker_blocked_share = 0.05;
    const std::string connect_and_preparation = format_summary(summary);
    EXPECT_NE(connect_and_preparation.find("Try: more --workers, a lower load, a higher "
                                           "--connect-concurrency, shorter prompts.\n"),
              std::string::npos)
        << connect_and_preparation;
}

TEST(FormatSummary, WaitingForMaxConnectionsIsOnlyANote) {
    RunSummary summary;
    summary.succeeded = 10;
    summary.pool_wait.count = 10;
    summary.pool_wait.p50 = std::chrono::microseconds(2500);
    EXPECT_FALSE(summary.client_saturated());
    const std::string out = format_summary(summary);
    EXPECT_EQ(out.find("WARNING"), std::string::npos) << out;
    EXPECT_NE(out.find("note: requests waited 2.50 ms (p50) for one of the --max-connections"),
              std::string::npos)
        << out;
}

TEST(FormatProgress, UnlimitedDrainShowsNoLimit) {
    ProgressSnapshot snap;
    snap.draining = true;
    snap.drain_elapsed_s = 3.0;
    snap.drain_timeout_s = 0.0;
    const std::string line = format_progress_line(snap);
    EXPECT_NE(line.find("drain"), std::string::npos);
    EXPECT_EQ(line.find("/ 0.0s"), std::string::npos) << line;
}

TEST(FormatSummary, ConnectionWaitRowOnlyIfAnyRequestWaited) {
    RunSummary summary;
    summary.connection_wait.count = 10;
    EXPECT_EQ(format_summary(summary).find("connection_wait"), std::string::npos);
    summary.connection_waits = 3;
    const std::string out = format_summary(summary);
    EXPECT_NE(out.find("  connection_wait mean="), std::string::npos) << out;
    EXPECT_NE(out.find("3 requests waited for a connection"), std::string::npos) << out;
}

// --- format_progress_line ---------------------------------------------------------------------

TEST(FormatProgressLine, DenominatorIsPlannedRunWithoutDrain) {
    ProgressSnapshot snap;
    snap.elapsed_s = 12.0;
    snap.total_s = 35.0;
    snap.drain_timeout_s = 30.0;
    const std::string line = format_progress_line(snap);
    EXPECT_NE(line.find("[  12.0s /   35.0s]"), std::string::npos) << line;
    EXPECT_EQ(line.find("drain"), std::string::npos) << "drain shown only while draining";
}

TEST(FormatProgressLine, ShowsDrainOnlyWhileDraining) {
    ProgressSnapshot snap;
    snap.elapsed_s = 36.5;
    snap.total_s = 35.0;
    snap.draining = true;
    snap.drain_elapsed_s = 1.5;
    snap.drain_timeout_s = 30.0;
    const std::string line = format_progress_line(snap);
    EXPECT_NE(line.find("[  35.0s /   35.0s] drain  1.5s / 30.0s"), std::string::npos) << line;
}

TEST(FormatSummary, TimedOutRequestsAreSaidToBeMissingFromTheLatencies) {
    RunSummary summary;
    summary.total_requests = 400;
    summary.errors_by_kind[ErrorKind::HttpError] = 5;
    EXPECT_EQ(format_summary(summary).find("timed out"), std::string::npos);
    summary.errors_by_kind[ErrorKind::TtftTimeout] = 1;
    EXPECT_NE(format_summary(summary).find("1 request (0.2%) timed out and is excluded"),
              std::string::npos)
        << format_summary(summary);
    // All limits count, each once.
    summary.errors_by_kind[ErrorKind::FirstByteTimeout] = 10;
    summary.errors_by_kind[ErrorKind::RequestTimeout] = 10;
    summary.errors_by_kind[ErrorKind::ConnectTimeout] = 10;
    summary.errors_by_kind[ErrorKind::ConnectionWaitTimeout] = 9;
    EXPECT_NE(format_summary(summary).find(
                  "40 requests (10.0%) timed out and are excluded from the latencies above\n"),
              std::string::npos)
        << format_summary(summary);
}

TEST(FormatSummary, CachedPromptTokens) {
    RunSummary summary;
    summary.succeeded = 10;
    EXPECT_NE(format_summary(summary).find("cached prompt tokens: n/a (not reported"),
              std::string::npos);
    summary.cache_reported = 10;
    summary.mean_cached_prompt_tokens = 300.0;
    summary.cached_prompt_share = 0.25;
    EXPECT_NE(format_summary(summary).find("cached prompt tokens: mean=300.0, 25.0% of input\n"),
              std::string::npos)
        << format_summary(summary);
    summary.cache_reported = 4;
    EXPECT_NE(format_summary(summary).find("of input (reported for 4 of 10 requests)\n"),
              std::string::npos);
}

TEST(RunSummary, PromptsSeenBeforeOnlyAboveTheThresholdAndWithoutSharedPrefixes) {
    RunSummary summary;
    EXPECT_FALSE(summary.prompts_seen_before()) << "not reported";
    summary.cached_prompt_share = 0.42;  // the chat template of a fresh run
    EXPECT_FALSE(summary.prompts_seen_before());
    summary.cached_prompt_share = RunSummary::kSeenBeforeShare;
    EXPECT_TRUE(summary.prompts_seen_before());
    summary.cached_prompt_share = 0.97;
    EXPECT_TRUE(summary.prompts_seen_before());
    summary.shared_prefix = true;
    EXPECT_FALSE(summary.prompts_seen_before()) << "cache hits are the point of --prefix-groups";
}

TEST(FormatSummary, WarnsWhenTheServerHadSeenThePromptsBefore) {
    RunSummary summary;
    summary.succeeded = summary.cache_reported = 10;
    summary.mean_cached_prompt_tokens = 55.0;
    summary.cached_prompt_share = 0.42;
    summary.seed = 42;
    EXPECT_EQ(format_summary(summary).find("seen these prompts before"), std::string::npos);
    summary.cached_prompt_share = 0.967;
    EXPECT_NE(format_summary(summary).find(
                  "WARNING: the server had 96.7% of the prompt tokens cached: it has likely seen "
                  "these prompts before (a rerun with the same --seed 42?), so TTFT is optimistic. "
                  "Use a new seed, or restart the server.\n"),
              std::string::npos)
        << format_summary(summary);
    summary.shared_prefix = true;
    EXPECT_EQ(format_summary(summary).find("seen these prompts before"), std::string::npos);
}

TEST(SuggestPreciseTimers, OnlyOnMacOsAndOnlyIfOff) {
    EXPECT_TRUE(suggest_precise_timers(false, Platform::MacOs));
    EXPECT_FALSE(suggest_precise_timers(true, Platform::MacOs));
    EXPECT_FALSE(suggest_precise_timers(false, Platform::Linux));
    EXPECT_FALSE(suggest_precise_timers(true, Platform::Linux));
#ifdef __APPLE__
    EXPECT_EQ(kPlatform, Platform::MacOs);
#else
    EXPECT_EQ(kPlatform, Platform::Linux);
#endif
}
