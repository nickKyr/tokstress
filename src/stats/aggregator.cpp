#include "tokstress/stats/aggregator.hpp"

#include "tokstress/stats/percentiles.hpp"

namespace tokstress::stats {

namespace {

[[nodiscard]] bool meets_slo(const RequestRecord& rec, const Slo& slo) {
    if (!rec.succeeded()) {
        return false;
    }
    if (slo.ttft) {
        const auto t = rec.ttft();
        if (!t || *t > *slo.ttft) {
            return false;
        }
    }
    if (slo.tpot) {
        const auto t = rec.tpot();
        if (!t || *t > *slo.tpot) {
            return false;
        }
    }
    if (slo.e2e) {
        const auto t = rec.e2e();
        if (!t || *t > *slo.e2e) {
            return false;
        }
    }
    return true;
}

/// Percentiles of waits, most of which are zero. HdrHistogram records 0 as its floor of 1 ns, which
/// would read as "1e-06 ms" for requests that did not wait at all: 1 ns or less is reported as 0,
/// and the mean comes from the exact `sum` instead of the floored values.
[[nodiscard]] Percentiles wait_percentiles(const Histogram& h, Duration sum) {
    Percentiles p = percentiles_from(h);
    for (Duration* v : {&p.p50, &p.p90, &p.p99, &p.max}) {
        if (*v <= Duration(1)) {
            *v = Duration::zero();
        }
    }
    p.mean = p.count > 0 ? sum / p.count : Duration::zero();
    return p;
}

}  // namespace

RunSummary Aggregator::aggregate(std::span<const RequestRecord> records, const Histogram& itl,
                                 const Histogram& schedule_delay, const Slo& slo,
                                 Duration measurement_window) {
    RunSummary summary;

    Histogram ttft_hist;
    Histogram tpot_hist;
    Histogram e2e_hist;
    Histogram wait_hist;
    Histogram pool_wait_hist;
    Histogram turn_wait_hist;
    std::uint64_t meeting_slo = 0;
    std::uint64_t prompt_reported = 0;  ///< succeeded requests whose `usage` gave a prompt size
    std::uint64_t cached_total = 0;
    std::uint64_t cached_of_total = 0;  ///< prompt tokens of the requests counted there
    std::uint64_t max_known = 0;        ///< succeeded requests with a known `max_tokens` cap
    std::uint64_t max_output_total = 0;
    // Summed exactly, for the means: the histograms count a zero wait as their 1 ns floor.
    Duration wait_sum{};
    Duration pool_wait_sum{};
    Duration turn_wait_sum{};

    for (const auto& rec : records) {
        if (rec.warmup) {
            // Excluded from every statistic, not just dropped from the latency histograms - a
            // warm-up request never counts toward total_requests, req/s or goodput either. Its
            // failures are kept apart, only to diagnose a run that failed.
            if (rec.error != ErrorKind::None) {
                summary.warmup_errors_by_kind[rec.error]++;
                if (rec.error == ErrorKind::HttpError) {
                    summary.warmup_http_errors_by_status[rec.http_status]++;
                }
            }
            continue;
        }
        summary.total_requests++;
        summary.retries += rec.retries;
        wait_hist.record(rec.connection_wait.count());
        pool_wait_hist.record((rec.connection_wait - rec.connect_turn_wait).count());
        turn_wait_hist.record(rec.connect_turn_wait.count());
        wait_sum += rec.connection_wait;
        pool_wait_sum += rec.connection_wait - rec.connect_turn_wait;
        turn_wait_sum += rec.connect_turn_wait;
        if (rec.connection_wait > Duration::zero()) {
            summary.connection_waits++;
        }
        if (rec.truncated) {
            summary.truncated++;
        }
        if (rec.error != ErrorKind::None) {
            summary.errors_by_kind[rec.error]++;
            if (rec.error == ErrorKind::HttpError) {
                summary.http_errors_by_status[rec.http_status]++;
            }
        }
        if (rec.succeeded()) {
            summary.succeeded++;
            summary.output_tokens_total += rec.output_tokens;
            summary.prompt_tokens_total += rec.prompt_tokens;
            if (rec.prompt_tokens > 0) {
                prompt_reported++;
            }
            if (rec.cached_prompt_tokens) {
                summary.cache_reported++;
                cached_total += *rec.cached_prompt_tokens;
                cached_of_total += rec.prompt_tokens;
            }
            if (rec.max_output_tokens > 0) {
                max_known++;
                max_output_total += rec.max_output_tokens;
            }
            switch (rec.effective_finish_reason()) {
                case FinishReason::Stop:
                    summary.finished_stop++;
                    break;
                case FinishReason::Length:
                    summary.finished_length++;
                    break;
                case FinishReason::Other:
                    summary.finished_other++;
                    break;
                case FinishReason::Unknown:
                    summary.finished_unknown++;
                    break;
            }
            summary.tokens_estimated = summary.tokens_estimated || rec.tokens_estimated;
            if (const auto t = rec.ttft()) {
                ttft_hist.record(t->count());
            }
            if (const auto t = rec.tpot()) {
                tpot_hist.record(t->count());
            }
            if (const auto t = rec.e2e()) {
                e2e_hist.record(t->count());
            }
        }
        if (meets_slo(rec, slo)) {
            meeting_slo++;
        }
    }

    summary.ttft = percentiles_from(ttft_hist);
    summary.tpot = percentiles_from(tpot_hist);
    summary.e2e = percentiles_from(e2e_hist);
    summary.itl = percentiles_from(itl);
    LogBinner itl_binner;
    itl.for_each_recorded([&itl_binner](std::int64_t value_ns, std::int64_t count) {
        itl_binner.add(static_cast<double>(value_ns) / 1e6, static_cast<std::uint64_t>(count));
    });
    summary.itl_bins = itl_binner.bins();
    summary.connection_wait = wait_percentiles(wait_hist, wait_sum);
    summary.pool_wait = wait_percentiles(pool_wait_hist, pool_wait_sum);
    summary.connect_turn_wait = wait_percentiles(turn_wait_hist, turn_wait_sum);
    summary.schedule_delay = percentiles_from(schedule_delay);

    const double window_s = std::chrono::duration<double>(measurement_window).count();
    if (window_s > 0.0) {
        summary.requests_per_s = static_cast<double>(summary.succeeded) / window_s;
        summary.attempted_per_s = static_cast<double>(summary.total_requests) / window_s;
        summary.output_tokens_per_s = static_cast<double>(summary.output_tokens_total) / window_s;
    }
    if (summary.succeeded > 0) {
        summary.mean_output_tokens = static_cast<double>(summary.output_tokens_total) /
                                     static_cast<double>(summary.succeeded);
    }
    if (prompt_reported > 0) {
        summary.mean_prompt_tokens =
            static_cast<double>(summary.prompt_tokens_total) / static_cast<double>(prompt_reported);
    }
    if (summary.cache_reported > 0) {
        summary.mean_cached_prompt_tokens =
            static_cast<double>(cached_total) / static_cast<double>(summary.cache_reported);
    }
    if (cached_of_total > 0) {
        summary.cached_prompt_share =
            static_cast<double>(cached_total) / static_cast<double>(cached_of_total);
    }
    if (max_known > 0) {
        summary.mean_max_output_tokens =
            static_cast<double>(max_output_total) / static_cast<double>(max_known);
    }
    if (slo.any()) {
        summary.goodput =
            summary.total_requests == 0
                ? 0.0
                : static_cast<double>(meeting_slo) / static_cast<double>(summary.total_requests);
    }
    return summary;
}

void Aggregator::add_prepare_waits(RunSummary& summary, std::span<const PrepareWaits> per_worker,
                                   Duration measurement_window) {
    Duration worst{};
    for (const auto& waits : per_worker) {
        summary.prepare_waits.merge_from(waits);
        worst = std::max(worst, waits.total);
    }
    if (measurement_window > Duration::zero()) {
        summary.worst_worker_blocked_share =
            std::chrono::duration<double>(worst).count() /
            std::chrono::duration<double>(measurement_window).count();
    }
}

}  // namespace tokstress::stats
