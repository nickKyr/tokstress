#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

#include "tokstress/report/html_page.hpp"
#include "tokstress/report/report_data.hpp"
#include "tokstress/stats/aggregator.hpp"
#include "tokstress/stats/histogram.hpp"

// The HTML report's data (docs/design.md 10.3-10.6), compared with golden files in
// tests/fixtures/report/. After an intended change, regenerate them with
//   TOKSTRESS_UPDATE_GOLDEN=1 ./build/dev/tests/tokstress_tests --gtest_filter='ReportData*'
// and review the diff.

using namespace tokstress;
using namespace std::chrono_literals;
using nlohmann::json;
using report::ReportRecord;

namespace {

/// Somewhere on the steady clock; the window starts here.
const TimePoint kWindowStart = TimePoint{} + 100s;

/// One request, in ms from the start of the window.
struct Req {
    double t_ms = 0.0;
    double ttft_ms = 0.0;  ///< 0: no first token
    double e2e_ms = 0.0;   ///< 0: never completed (truncated)
    std::uint32_t tokens = 16;
    ErrorKind error = ErrorKind::None;
    std::uint16_t status = 200;
    std::optional<std::uint32_t> cached{};
};

[[nodiscard]] TimePoint at(double ms) {
    return kWindowStart +
           std::chrono::duration_cast<Duration>(std::chrono::duration<double, std::milli>(ms));
}

[[nodiscard]] std::vector<stats::RequestRecord> make_records(const std::vector<Req>& reqs) {
    std::vector<stats::RequestRecord> records;
    std::uint64_t seq = 0;
    for (const auto& q : reqs) {
        stats::RequestRecord r;
        r.seq = seq++;
        r.warmup = q.t_ms < 0.0;
        r.scheduled = at(q.t_ms);
        r.sent = at(q.t_ms + 0.1);
        r.error = q.error;
        r.http_status = q.status;
        r.prompt_tokens = 60;
        r.cached_prompt_tokens = q.cached;
        r.max_output_tokens = 16;
        if (q.ttft_ms > 0.0) {
            r.first_token = at(q.t_ms + q.ttft_ms);
            r.output_tokens = q.tokens;
            r.content_events = q.tokens;
            r.finish_reason = FinishReason::Length;
        }
        if (q.e2e_ms > 0.0) {
            r.completed = at(q.t_ms + q.e2e_ms);
        } else {
            r.truncated = true;
        }
        records.push_back(r);
    }
    return records;
}

/// The summary `Engine::run()` would make of `records`.
[[nodiscard]] stats::RunSummary summarize(const std::vector<stats::RequestRecord>& records,
                                          const RunConfig& config, Duration window) {
    stats::Histogram itl;
    stats::Histogram schedule_delay;
    for (const auto& r : records) {
        schedule_delay.record(std::chrono::nanoseconds(100us).count());
        if (const auto tpot = r.tpot(); tpot && !r.warmup) {
            for (std::uint32_t i = 1; i < r.output_tokens; ++i) {
                itl.record(tpot->count());
            }
        }
    }
    auto summary = stats::Aggregator::aggregate(records, itl, schedule_delay, config.slo, window);
    summary.window_start = kWindowStart;
    summary.window = window;
    summary.tokstress_version = "0.5.0-test";
    summary.platform = "test platform";
    summary.seed = 42;
    return summary;
}

[[nodiscard]] RunConfig config_for(Duration duration, Duration warmup) {
    RunConfig cfg;
    cfg.url = "http://localhost:8080/v1";
    cfg.model = "test-model";
    cfg.concurrency = 4;
    cfg.workers = 2;
    cfg.duration = duration;
    cfg.warmup = warmup;
    return cfg;
}

const report::PageInfo kPage{"2026-12-13T12:00:00Z", "tokstress test", report::Platform::Linux};

[[nodiscard]] json build(const std::vector<stats::RequestRecord>& records, const RunConfig& cfg,
                         const stats::RunSummary& summary) {
    return report::build_run_report({cfg, summary, "url = \"http://localhost:8080/v1\"\n", kPage,
                                     std::nullopt, report::visit_records(records, kWindowStart)});
}

/// JSON for a golden file: objects one key per line, arrays of numbers (the timelines) on one line,
/// so that a change shows as a readable diff.
void golden_text(const json& j, std::string& out, int indent) {
    const std::string pad(static_cast<std::size_t>(indent), ' ');
    const std::string inner(static_cast<std::size_t>(indent + 2), ' ');
    if (j.is_object() && !j.empty()) {
        out += "{\n";
        std::size_t i = 0;
        for (const auto& [key, value] : j.items()) {
            out += inner + json(key).dump() + ": ";
            golden_text(value, out, indent + 2);
            out += (++i < j.size() ? ",\n" : "\n");
        }
        out += pad + "}";
    } else if (j.is_array() && !j.empty() && (j.front().is_object() || j.front().is_string())) {
        out += "[\n";
        for (std::size_t i = 0; i < j.size(); ++i) {
            out += inner;
            golden_text(j[i], out, indent + 2);
            out += (i + 1 < j.size() ? ",\n" : "\n");
        }
        out += pad + "]";
    } else {
        out += j.dump();
    }
}

/// With TOKSTRESS_REPORT_PAGES=<dir>, the page of each case is also written there, to look at in a
/// browser (and for the browser test, docs/design.md 10.12).
void write_page(const json& data, const std::string& name) {
    if (const char* dir = std::getenv("TOKSTRESS_REPORT_PAGES")) {
        std::filesystem::create_directories(dir);
        std::ofstream(std::filesystem::path(dir) / (name + ".html")) << report::render_html(data);
    }
}

void expect_golden(const json& data, const std::string& name) {
    write_page(data, name);
    std::string text;
    golden_text(data, text, 0);
    text += '\n';
    const auto path = std::filesystem::path(TOKSTRESS_FIXTURES_DIR) / "report" / (name + ".json");
    if (std::getenv("TOKSTRESS_UPDATE_GOLDEN") != nullptr) {
        std::filesystem::create_directories(path.parent_path());
        std::ofstream(path) << text;
        GTEST_SKIP() << "wrote " << path;
    }
    std::ifstream file(path);
    ASSERT_TRUE(file) << path << " is missing; see the comment at the top of this file";
    const std::string expected{std::istreambuf_iterator<char>(file),
                               std::istreambuf_iterator<char>()};
    EXPECT_EQ(text, expected) << "differs from " << path;
}

/// 4 streams for 2 s of warm-up and 10 s, with a few timeouts and two requests still running at
/// the end: no SLOs, no cache reporting.
[[nodiscard]] std::vector<Req> short_run() {
    std::vector<Req> reqs;
    int i = 0;
    for (double t = -2000.0; t < 9800.0; t += 125.0, ++i) {
        Req q{.t_ms = t};
        if (i % 23 == 5) {
            q.error = ErrorKind::TtftTimeout;
            q.e2e_ms = 500.0;  // failed: no first token, but it completed
        } else {
            q.ttft_ms = 40.0 + (i % 7) * 5.0;
            q.e2e_ms = q.ttft_ms + 300.0 + (i % 5) * 20.0;
        }
        reqs.push_back(q);
    }
    reqs.push_back({.t_ms = 9850.0, .ttft_ms = 45.0});  // truncated: still streaming at the end
    reqs.push_back({.t_ms = 9900.0});                   // truncated before its first token
    return reqs;
}

}  // namespace

TEST(ReportData, ShortRunKeepsTenPointsAndHasWarmup) {
    const auto cfg = config_for(10s, 2s);
    const auto records = make_records(short_run());
    const auto summary = summarize(records, cfg, cfg.duration);
    const auto data = build(records, cfg, summary);

    const auto& timeline = data["timeline"];
    EXPECT_EQ(timeline["bucket_s"], 1.0)
        << "about 100 requests over 12 s: 10 points rather than 20 requests each";
    EXPECT_EQ(timeline["start_s"], -2.0) << "from the start of the warm-up";
    EXPECT_EQ(timeline["warmup_end_s"], 0.0);
    EXPECT_TRUE(timeline["abort_s"].is_null());
    EXPECT_TRUE(data["headline"]["goodput"].is_null()) << "no SLOs";
    EXPECT_TRUE(data["headline"]["cached_prompt_share"].is_null()) << "no cache reporting";
    expect_golden(data, "short_run");
}

TEST(ReportData, LongRunHasCoarserBuckets) {
    // 1,100 s at 1 request per second, slower in the middle; SLO and cache reporting on.
    auto cfg = config_for(1100s, 0s);
    cfg.slo.ttft = 500ms;
    std::vector<Req> reqs;
    for (int i = 0; i < 1100; ++i) {
        const double t = i * 1000.0 + (i * 37 % 1000) * 0.5;
        const bool slow = t >= 500'000.0 && t < 600'000.0;
        const double ttft = (100.0 + (i * 13 % 50) * 10.0) * (slow ? 3.0 : 1.0);
        reqs.push_back({.t_ms = t, .ttft_ms = ttft, .e2e_ms = ttft + 400.0, .cached = 20});
    }
    const auto records = make_records(reqs);
    const auto summary = summarize(records, cfg, cfg.duration);
    const auto data = build(records, cfg, summary);
    EXPECT_EQ(data["timeline"]["bucket_s"], 30.0)
        << "1 request per second: 20 s would average 19.6";
    // Goodput below --sweep-min-goodput (90%) is said in words, not only in a tile.
    bool missed = false;
    for (const auto& line : data["verdict"]) {
        missed = missed || line["text"] ==
                               "24.2% of requests missed an SLO (TTFT 500 ms): goodput 75.82% is "
                               "below 90%";
    }
    EXPECT_TRUE(missed) << data["verdict"];
    EXPECT_FALSE(data["headline"]["goodput"].is_null());
    EXPECT_FALSE(data["headline"]["cached_prompt_share"].is_null());
    expect_golden(data, "long_run");
}

TEST(ReportData, AbortedRunMarksTheAbort) {
    auto cfg = config_for(10s, 0s);
    std::vector<Req> reqs;
    for (double t = 0.0; t < 6000.0; t += 100.0) {
        if (t < 4000.0) {
            reqs.push_back({.t_ms = t, .ttft_ms = 50.0, .e2e_ms = 300.0});
        } else {
            reqs.push_back(
                {.t_ms = t, .e2e_ms = 1.0, .error = ErrorKind::ConnectRefused, .status = 0});
        }
    }
    reqs.push_back({.t_ms = 3900.0, .ttft_ms = 50.0});  // cut off by the abort
    const auto records = make_records(reqs);
    auto summary = summarize(records, cfg, 6s);
    summary.abort_reason = "no token and no successful request for 2 s (test)";
    const auto data = build(records, cfg, summary);
    EXPECT_EQ(data["timeline"]["abort_s"], 6.0);
    EXPECT_EQ(data["verdict"][0]["level"], "warning");
    expect_golden(data, "aborted_run");
}

TEST(ReportData, RunWithOnlyErrors) {
    auto cfg = config_for(10s, 0s);
    std::vector<Req> reqs;
    for (double t = 0.0; t < 3000.0; t += 100.0) {
        reqs.push_back({.t_ms = t, .e2e_ms = 2.0, .error = ErrorKind::HttpError, .status = 404});
    }
    const auto records = make_records(reqs);
    const auto summary = summarize(records, cfg, cfg.duration);
    const auto data = build(records, cfg, summary);
    EXPECT_TRUE(data["headline"]["ttft_p50_ms"].is_null());
    EXPECT_TRUE(data["distributions"]["ttft"]["bins"].empty());
    EXPECT_EQ(data["timeline"]["errors"]["http_error"].size(), data["timeline"]["t_s"].size());
    bool hint = false;
    for (const auto& line : data["verdict"]) {
        hint = hint || line["text"].get<std::string>().find("404") != std::string::npos;
    }
    EXPECT_TRUE(hint) << "the 404 hint the terminal prints";
    expect_golden(data, "errors_only");
}

TEST(ReportData, SweepPageCompleteAndWhileRunning) {
    auto base = config_for(10s, 0s);
    base.slo.ttft = 500ms;
    base.sweep.levels = "1:4:x2";
    base.seed = 7;
    engine::SweepResult result;
    result.levels = {1, 2, 4};
    result.basis = engine::KneeBasis::Slo;
    const auto records = make_records(short_run());
    for (const double level : {1.0, 2.0, 4.0}) {
        auto summary = summarize(records, base, base.duration);
        summary.goodput = level < 4.0 ? 1.0 : 0.5;
        result.steps.push_back({level, "out/sweep/step-0" + std::to_string(result.steps.size() + 1),
                                summary, level < 4.0});
    }
    result.stop = engine::SweepStop::BelowGoodput;
    engine::conclude(result);
    const auto data = report::build_sweep_report(result, base, "sweep = 1\n", kPage, true);
    EXPECT_EQ(data["sweep"]["knee"], 1);
    EXPECT_EQ(data["run"]["seed"], "7") << "the sweep's seed, not its first level's";
    EXPECT_TRUE(data["sweep"]["log_x"]);
    EXPECT_EQ(data["sweep"]["steps"][0]["page"], "step-01/report.html")
        << "relative to the sweep's directory, so it can be moved";
    expect_golden(data, "sweep");

    result.steps.pop_back();
    const auto running = report::build_sweep_report(result, base, "", kPage, false);
    EXPECT_FALSE(running["sweep"]["complete"]);
    EXPECT_EQ(running["sweep"]["conclusion"], json::array({"sweep incomplete: 2 of 3 levels run"}));
    EXPECT_TRUE(running["sweep"]["knee"].is_null());
    write_page(running, "sweep_incomplete");
}

namespace {

/// `n` quick successful requests spread over [from_ms, to_ms): enough requests for 1 s buckets,
/// away from the buckets a test looks at.
void add_fillers(std::vector<Req>& reqs, int n, double from_ms, double to_ms) {
    for (int i = 0; i < n; ++i) {
        reqs.push_back(
            {.t_ms = from_ms + (to_ms - from_ms) * i / n, .ttft_ms = 10.0, .e2e_ms = 20.0});
    }
}

}  // namespace

TEST(ReportData, PercentilesNeedEnoughRequestsInABucket) {
    // Buckets of 1 s with 100, 99, 10, 9 and 1 successful requests, then none.
    auto cfg = config_for(30s, 0s);
    std::vector<Req> reqs;
    const int per_bucket[] = {100, 99, 10, 9, 1, 0};
    for (int b = 0; b < 6; ++b) {
        for (int i = 0; i < per_bucket[b]; ++i) {
            reqs.push_back({.t_ms = b * 1000.0 + i, .ttft_ms = 10.0 + i, .e2e_ms = 50.0 + i});
        }
    }
    add_fillers(reqs, 400, 7'000.0, 25'000.0);  // 1 s buckets: over 20 requests each on average
    const auto records = make_records(reqs);
    const auto data = build(records, cfg, summarize(records, cfg, cfg.duration));
    const auto& t = data["timeline"];
    ASSERT_EQ(t["bucket_s"], 1.0);
    const auto present = [&t](const char* series, int bucket) {
        return !t[series][static_cast<std::size_t>(bucket)].is_null();
    };
    EXPECT_EQ(t["latency_samples"][0], 100);
    EXPECT_TRUE(present("ttft_p99_ms", 0)) << "100 requests";
    EXPECT_FALSE(present("ttft_p99_ms", 1)) << "99 requests";
    EXPECT_TRUE(present("ttft_p90_ms", 2)) << "10 requests";
    EXPECT_FALSE(present("ttft_p90_ms", 3)) << "9 requests";
    EXPECT_TRUE(present("ttft_p50_ms", 4)) << "1 request";
    EXPECT_FALSE(present("ttft_p50_ms", 5)) << "none: a gap, not a zero";
    EXPECT_TRUE(present("e2e_p99_ms", 0));
    EXPECT_FALSE(present("e2e_p90_ms", 3));
    // The value is within a bin (1.1%) of the exact nearest-rank percentile.
    EXPECT_NEAR(t["ttft_p50_ms"][0].get<double>(), 59.0, 59.0 * 0.011);
    EXPECT_NEAR(t["ttft_p99_ms"][0].get<double>(), 108.0, 108.0 * 0.011);
}

TEST(ReportData, InFlightIsTheTimeWeightedMeanOnTheWire) {
    auto cfg = config_for(30s, 0s);
    // Sent 0.1 ms after being scheduled (make_records): on the wire 0.1-1500.1 and 500.1-1000.1.
    std::vector<Req> reqs{{.t_ms = 0.0, .ttft_ms = 10.0, .e2e_ms = 1500.0},
                          {.t_ms = 500.0, .ttft_ms = 10.0, .e2e_ms = 500.0},
                          {.t_ms = 25'000.0, .ttft_ms = 10.0, .e2e_ms = 10.0}};
    add_fillers(reqs, 600, 5'000.0, 25'000.0);  // for 1 s buckets, away from the first two
    const auto records = make_records(reqs);
    const auto data = build(records, cfg, summarize(records, cfg, cfg.duration));
    ASSERT_EQ(data["timeline"]["bucket_s"], 1.0);
    const auto& flight = data["timeline"]["in_flight"];
    EXPECT_NEAR(flight[0].get<double>(), (999.9 + 500.0) / 1000.0, 1e-3);
    EXPECT_NEAR(flight[1].get<double>(), 500.1 / 1000.0, 1e-3);
    EXPECT_EQ(flight[2].get<double>(), 0.0);
    // Completions count where they end: the first at 1.5 s, the second at 1.0 s.
    EXPECT_EQ(data["timeline"]["successful_rps"][1], 2.0);
}

TEST(ReportData, BucketSizeRule) {
    using report::timeline_bucket_ms;
    // About 20 requests per bucket: a minute at ~5.5 req/s (the llama.cpp run) gets 5 s.
    EXPECT_EQ(timeline_bucket_ms(0.0, 60'000.0, 330), 5'000);
    // Dense, but at least 1 s over 20 s or more.
    EXPECT_EQ(timeline_bucket_ms(0.0, 60'000.0, 60'000), 1'000);
    // At most 1,000 points: an hour at 1,000 req/s.
    EXPECT_EQ(timeline_bucket_ms(-5'000.0, 3'635'000.0, 3'600'000), 5'000);
    // Short and dense: sub-second.
    EXPECT_EQ(timeline_bucket_ms(0.0, 10'000.0, 100'000), 100);
    // Too few requests for 20 per bucket over 10 points: 10 points, fewer requests each.
    EXPECT_EQ(timeline_bucket_ms(0.0, 3'000.0, 30), 200);
    EXPECT_EQ(timeline_bucket_ms(0.0, 25'000.0, 3), 2'000);
    EXPECT_EQ(timeline_bucket_ms(0.0, 30'000.0, 0), 2'000);
    // From the warm-up (before 0), a span always straddles 0: the search still ends.
    EXPECT_EQ(timeline_bucket_ms(-5'000.0, 3'635'000.0, 10), 300'000);
    // Beyond an hour per bucket: doubled.
    EXPECT_EQ(timeline_bucket_ms(0.0, 1e10, 1'000'000'000), 14'400'000);
}

TEST(ReportData, WithoutTimesThereIsNoTimelineButTheRestIsThere) {
    // Results from before 0.5.0 have no t_ms.
    const auto cfg = config_for(10s, 0s);
    const auto records = make_records(short_run());
    const auto summary = summarize(records, cfg, cfg.duration);
    const report::RecordVisitor old_files = [&records](const auto& fn) {
        for (const auto& r : records) {
            auto copy = report::to_report_record(r, kWindowStart);
            copy.t_ms.reset();
            copy.end_ms.reset();
            fn(copy);
        }
    };
    const auto data = report::build_run_report({cfg, summary, "", kPage, std::nullopt, old_files});
    EXPECT_EQ(data["timeline"], json({{"reason", "no_times"}}));
    write_page(data, "older_results");
    EXPECT_FALSE(data["distributions"]["ttft"]["bins"].empty());
    EXPECT_TRUE(data["config_toml"].is_null());

    const auto summary_only = report::build_run_report({cfg, summary, "", kPage, std::nullopt, {}});
    EXPECT_EQ(summary_only["timeline"], json({{"reason", "no_records"}}));
    write_page(summary_only, "summary_only");
    EXPECT_TRUE(summary_only["distributions"]["ttft"]["bins"].is_null());
    EXPECT_FALSE(summary_only["distributions"]["itl"]["bins"].empty()) << "from summary.json";
}

TEST(ReportData, DistributionsHaveAtMost200BinsAndTheSummarysMarkers) {
    auto cfg = config_for(30s, 0s);
    std::vector<Req> reqs;
    for (double ttft = 0.002; ttft < 3.0e6; ttft *= 1.05) {  // 2 us to 50 min
        reqs.push_back({.t_ms = 0.0, .ttft_ms = ttft, .e2e_ms = ttft + 1.0});
    }
    const auto records = make_records(reqs);
    const auto summary = summarize(records, cfg, cfg.duration);
    const auto data = build(records, cfg, summary);
    const auto& ttft = data["distributions"]["ttft"];
    EXPECT_LE(ttft["bins"].size(), stats::kMaxBins);
    EXPECT_EQ(ttft["p99_ms"], tokstress::to_millis(summary.ttft.p99))
        << "the terminal's number, not one estimated from bins";
    EXPECT_LE(data["distributions"]["itl"]["bins"].size(), stats::kMaxBins);
}

TEST(ReportData, TheGoodputNoteIsForGoodputBelowTheSweepsThreshold) {
    auto cfg = config_for(10s, 0s);
    cfg.slo.ttft = 500ms;
    cfg.slo.e2e = 2s;
    stats::RunSummary summary;
    const auto note = [&](double goodput) {
        summary.goodput = goodput;
        const auto data = report::build_run_report({cfg, summary, "", kPage, std::nullopt, {}});
        for (const auto& line : data["verdict"]) {
            if (line["text"].get<std::string>().find("missed an SLO") != std::string::npos) {
                return line["text"].get<std::string>();
            }
        }
        return std::string();
    };
    EXPECT_EQ(note(0.89),
              "11.0% of requests missed an SLO (TTFT 500 ms, E2E 2000 ms): goodput "
              "89.00% is below 90%");
    EXPECT_EQ(note(0.90), "") << "--sweep-min-goodput itself passes";
    EXPECT_EQ(note(0.95), "");
    cfg.sweep.min_goodput = 0.99;
    EXPECT_NE(note(0.95), "") << "the threshold is --sweep-min-goodput";
}
