#include "tokstress/report/stdout_table_reporter.hpp"

#include <fmt/format.h>

#include <iostream>
#include <iterator>

#include "saturation.hpp"

namespace tokstress::report {

namespace {

void append_metric_row(std::string& out, std::string_view name, const stats::Percentiles& p) {
    if (p.count == 0) {
        fmt::format_to(std::back_inserter(out), "  {:<15} n/a  (n=0)\n", name);
        return;
    }
    fmt::format_to(std::back_inserter(out),
                   "  {:<15} mean={:>8.2f}ms  p50={:>8.2f}ms  p90={:>8.2f}ms  p99={:>8.2f}ms  "
                   "max={:>8.2f}ms  (n={})\n",
                   name, tokstress::to_millis(p.mean), tokstress::to_millis(p.p50),
                   tokstress::to_millis(p.p90), tokstress::to_millis(p.p99),
                   tokstress::to_millis(p.max), p.count);
}

}  // namespace

std::vector<SummaryNotice> summary_notices(const stats::RunSummary& summary, Platform platform) {
    using Level = SummaryNotice::Level;
    std::vector<SummaryNotice> notices;
    if (const auto n = summary.timed_out(); n > 0) {
        notices.push_back(
            {Level::Note,
             fmt::format("{} {} ({:.1f}%) timed out and {} excluded from the latencies above", n,
                         n == 1 ? "request" : "requests", summary.timed_out_rate() * 100.0,
                         n == 1 ? "is" : "are")});
    }
    // One cause keeps its own warning; several get one, with every remedy once.
    const int causes = saturation_cause_count(summary);
    if (causes > 1) {
        notices.push_back(
            {Level::Warning,
             fmt::format(
                 "client saturated, which is included in the latencies above. {}",
                 merged_saturation_advice(summary, {.precise_timers_help = suggest_precise_timers(
                                                        summary.precise_timers, platform)}))});
    } else if (causes == 1) {
        if (summary.sends_late()) {
            notices.push_back(
                {Level::Warning,
                 fmt::format("client saturated: requests were sent {:.2f} ms late (schedule_delay "
                             "p50), which is included in the latencies above. Use more --workers "
                             "or a lower --rate{}",
                             tokstress::to_millis(summary.schedule_delay.p50),
                             suggest_precise_timers(summary.precise_timers, platform)
                                 ? ", or --precise-timers if the client is mostly idle (macOS "
                                   "timers wake ~1 ms late)."
                                 : ", or stop other processes competing for the CPU.")});
        }
        if (summary.waits_to_connect()) {
            notices.push_back(
                {Level::Warning,
                 fmt::format("client saturated: requests waited {:.2f} ms for their turn to "
                             "connect (p50), which is included in the latencies above. Raise "
                             "--connect-concurrency or lower the load.",
                             tokstress::to_millis(summary.connect_turn_wait.p50))});
        }
        if (summary.waits_for_preparation()) {
            notices.push_back(
                {Level::Warning,
                 fmt::format("client saturated: request preparation blocked a worker for {:.1f}% "
                             "of the run ({} {} not ready in time, the longest wait was {:.2f} "
                             "ms), which also delays the tokens of its other streams. Use more "
                             "--workers or shorter prompts.",
                             summary.worst_worker_blocked_share * 100.0,
                             summary.prepare_waits.count,
                             summary.prepare_waits.count == 1 ? "request was" : "requests were",
                             tokstress::to_millis(summary.prepare_waits.longest))});
        }
    }
    if (summary.waits_for_free_connection()) {
        notices.push_back(
            {Level::Note,
             fmt::format("requests waited {:.2f} ms (p50) for one of the --max-connections "
                         "connections, which is included in the latencies above.",
                         tokstress::to_millis(summary.pool_wait.p50))});
    }
    if (summary.prompts_seen_before()) {
        notices.push_back(
            {Level::Warning,
             fmt::format("the server had {:.1f}% of the prompt tokens cached: it has likely seen "
                         "these prompts before (a rerun with the same --seed {}?), so TTFT is "
                         "optimistic. Use a new seed, or restart the server.",
                         summary.cached_prompt_share.value_or(0.0) * 100.0, summary.seed)});
    }
    return notices;
}

std::string format_summary(const stats::RunSummary& summary, Platform platform) {
    std::string out;
    auto it = std::back_inserter(out);
    fmt::format_to(it, "\n=== tokstress summary ===\n");
    if (summary.abort_reason) {
        fmt::format_to(it, "ABORTED: {}; results are partial\n", *summary.abort_reason);
    }
    fmt::format_to(it,
                   "requests: {} measured, {} succeeded, {} truncated, {} errors ({:.2f}% error "
                   "rate)\n",
                   summary.total_requests, summary.succeeded, summary.truncated,
                   summary.error_count(), summary.error_rate() * 100.0);
    for (const auto& [kind, count] : summary.errors_by_kind) {
        fmt::format_to(it, "  - {}: {}\n", to_string(kind), count);
        if (kind == ErrorKind::HttpError) {
            for (const auto& [status, status_count] : summary.http_errors_by_status) {
                fmt::format_to(it, "      {}: {}\n", status, status_count);
            }
        }
    }
    if (summary.retries > 0) {
        fmt::format_to(it, "retries: {} (reused connection had been closed by the server)\n",
                       summary.retries);
    }
    const std::string_view est = summary.tokens_estimated ? " (est.)" : "";
    fmt::format_to(it, "throughput: {:.2f} req/s, {:.1f} tok/s{} (attempted: {:.2f} req/s)\n",
                   summary.requests_per_s, summary.output_tokens_per_s, est,
                   summary.attempted_per_s);

    // Per-request means: an output mean far below the requested max_tokens means the model is
    // stopping early, which changes how TPOT and tok/s should be read.
    fmt::format_to(it, "tokens/request: input mean=");
    if (summary.mean_prompt_tokens) {
        fmt::format_to(it, "{:.1f}", *summary.mean_prompt_tokens);
    } else {
        fmt::format_to(it, "n/a (no usage)");
    }
    fmt::format_to(it, ", output mean={:.1f}{}", summary.mean_output_tokens, est);
    if (summary.mean_max_output_tokens) {
        fmt::format_to(it, " (max_tokens mean={:.1f})", *summary.mean_max_output_tokens);
    }
    fmt::format_to(it, "\n");

    fmt::format_to(it, "cached prompt tokens: ");
    if (summary.mean_cached_prompt_tokens) {
        fmt::format_to(it, "mean={:.1f}", *summary.mean_cached_prompt_tokens);
        if (summary.cached_prompt_share) {
            fmt::format_to(it, ", {:.1f}% of input", *summary.cached_prompt_share * 100.0);
        }
        if (summary.cache_reported < summary.succeeded) {
            fmt::format_to(it, " (reported for {} of {} requests)", summary.cache_reported,
                           summary.succeeded);
        }
        fmt::format_to(it, "\n");
    } else {
        fmt::format_to(it, "n/a (not reported by the server)\n");
    }

    fmt::format_to(it, "finish: {} hit length limit, {} stopped early", summary.finished_length,
                   summary.finished_stop);
    if (summary.finished_other > 0) {
        fmt::format_to(it, ", {} other", summary.finished_other);
    }
    if (summary.finished_unknown > 0) {
        fmt::format_to(it, ", {} unknown (no finish_reason or usage)", summary.finished_unknown);
    }
    fmt::format_to(it, "\n");

    if (summary.goodput) {
        fmt::format_to(it, "goodput: {:.2f}%\n", *summary.goodput * 100.0);
    } else {
        fmt::format_to(it, "goodput: n/a (no SLOs set)\n");
    }
    fmt::format_to(it, "latency:\n");
    append_metric_row(out, "ttft", summary.ttft);
    append_metric_row(out, "tpot", summary.tpot);
    append_metric_row(out, "itl", summary.itl);
    append_metric_row(out, "e2e", summary.e2e);
    append_metric_row(out, "schedule_delay", summary.schedule_delay);
    if (summary.connection_waits > 0) {
        append_metric_row(out, "connection_wait", summary.connection_wait);
        fmt::format_to(it, "  ({} requests waited for a connection; included in ttft and e2e)\n",
                       summary.connection_waits);
    }
    for (const auto& notice : summary_notices(summary, platform)) {
        fmt::format_to(
            it, "{}{}\n",
            notice.level == SummaryNotice::Level::Warning ? "WARNING: " : "note: ", notice.text);
    }
    return out;
}

void StdoutTableReporter::on_finish(const stats::RunSummary& summary,
                                    std::span<const stats::RequestRecord> /*records*/) {
    fmt::print("{}", format_summary(summary));
    std::cout.flush();
}

}  // namespace tokstress::report
