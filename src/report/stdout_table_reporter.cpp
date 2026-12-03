#include "tokstress/report/stdout_table_reporter.hpp"

#include <fmt/format.h>

#include <iostream>
#include <iterator>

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

std::string format_summary(const stats::RunSummary& summary) {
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
    if (summary.sends_late()) {
        fmt::format_to(
            it,
            "WARNING: client saturated: requests were sent {:.2f} ms late (schedule_delay "
            "p50), which is included in the latencies above. Use more --workers or a lower "
            "--rate",
            tokstress::to_millis(summary.schedule_delay.p50));
        fmt::format_to(it, "{}\n",
                       summary.precise_timers
                           ? "."
                           : ", or --precise-timers if the client is mostly idle (OS timers can be "
                             "~1 ms late, notably on macOS).");
    }
    if (summary.waits_to_connect()) {
        fmt::format_to(it,
                       "WARNING: client saturated: requests waited {:.2f} ms for their turn to "
                       "connect (p50), which is included in the latencies above. Raise "
                       "--connect-concurrency or lower the load.\n",
                       tokstress::to_millis(summary.connect_turn_wait.p50));
    }
    if (summary.waits_for_free_connection()) {
        fmt::format_to(it,
                       "note: requests waited {:.2f} ms (p50) for one of the --max-connections "
                       "connections, which is included in the latencies above.\n",
                       tokstress::to_millis(summary.pool_wait.p50));
    }
    return out;
}

void StdoutTableReporter::on_finish(const stats::RunSummary& summary,
                                    std::span<const stats::RequestRecord> /*records*/) {
    fmt::print("{}", format_summary(summary));
    std::cout.flush();
}

}  // namespace tokstress::report
