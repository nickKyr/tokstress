// Building the HTML report at the end of a run, data and page (docs/design.md 10.1 and 10.4): time
// and size for a 1-minute run at 1,000 req/s and for 1 million requests over an hour. Off the
// measured path: it runs after the run has ended, but it must stay fast (spec: under 2 s for 1
// million requests).
#include <benchmark/benchmark.h>

#include <chrono>
#include <cstddef>
#include <random>
#include <vector>

#include "tokstress/report/html_page.hpp"
#include "tokstress/report/report_data.hpp"
#include "tokstress/stats/aggregator.hpp"
#include "tokstress/stats/histogram.hpp"

namespace {

using namespace std::chrono_literals;
using tokstress::TimePoint;

const TimePoint kWindowStart = TimePoint{} + 100s;

/// `n` requests spread evenly over `span`, with log-normal latencies and 1% timeouts.
std::vector<tokstress::stats::RequestRecord> synthetic_run(std::size_t n,
                                                           std::chrono::seconds span) {
    std::mt19937_64 rng(1);
    std::lognormal_distribution<double> ttft_ms(4.0, 0.5);  // ~55 ms median
    std::lognormal_distribution<double> e2e_extra_ms(6.0, 0.3);
    std::vector<tokstress::stats::RequestRecord> records(n);
    const auto step = std::chrono::duration_cast<tokstress::Duration>(span) / n;
    for (std::size_t i = 0; i < n; ++i) {
        auto& r = records[i];
        r.seq = i;
        r.scheduled = kWindowStart + step * static_cast<long long>(i);
        r.sent = r.scheduled + 50us;
        const auto ttft = std::chrono::duration<double, std::milli>(ttft_ms(rng));
        const auto e2e = ttft + std::chrono::duration<double, std::milli>(e2e_extra_ms(rng));
        r.completed = r.scheduled + std::chrono::duration_cast<tokstress::Duration>(e2e);
        if (i % 100 == 0) {
            r.error = tokstress::ErrorKind::TtftTimeout;
            continue;
        }
        r.first_token = r.scheduled + std::chrono::duration_cast<tokstress::Duration>(ttft);
        r.output_tokens = 64;
        r.content_events = 64;
    }
    return records;
}

void build_report(benchmark::State& state, std::chrono::seconds span) {
    const auto n = static_cast<std::size_t>(state.range(0));
    const auto records = synthetic_run(n, span);
    tokstress::RunConfig config;
    config.duration = span;
    tokstress::stats::Histogram itl;
    tokstress::stats::Histogram schedule_delay;
    auto summary =
        tokstress::stats::Aggregator::aggregate(records, itl, schedule_delay, config.slo, span);
    summary.window_start = kWindowStart;
    summary.window = span;

    std::size_t json_bytes = 0;
    std::size_t page_bytes = 0;
    for ([[maybe_unused]] auto _ : state) {
        const auto data = tokstress::report::build_run_report(
            {config,
             summary,
             "",
             {"2026-12-13T12:00:00Z", "bench", tokstress::report::kPlatform},
             std::nullopt,
             tokstress::report::visit_records(records, kWindowStart)});
        json_bytes = data.dump().size();
        page_bytes = tokstress::report::render_html(data).size();  // the whole page, as written
        benchmark::DoNotOptimize(page_bytes);
    }
    state.counters["n"] = static_cast<double>(n);
    state.counters["threads"] = 1;
    state.counters["json_kb"] = static_cast<double>(json_bytes) / 1024.0;
    state.counters["page_kb"] = static_cast<double>(page_bytes) / 1024.0;
}

}  // namespace

// 1 minute at 1,000 req/s.
static void BM_ReportDataOneMinute(benchmark::State& state) {
    build_report(state, 60s);
}

// 1 million requests over an hour: as many buckets as an hour at 1,000 req/s (5 s each).
static void BM_ReportDataOneHour(benchmark::State& state) {
    build_report(state, 3600s);
}

BENCHMARK(BM_ReportDataOneMinute)->Args({60'000, 1})->UseRealTime()->Unit(benchmark::kMillisecond);
BENCHMARK(BM_ReportDataOneHour)
    ->Args({1'000'000, 1})
    ->Iterations(3)
    ->UseRealTime()
    ->Unit(benchmark::kMillisecond);
