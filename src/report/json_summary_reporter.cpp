#include "tokstress/report/json_summary_reporter.hpp"

#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <optional>

#include "summary_json.hpp"

namespace tokstress::report {

namespace {

nlohmann::json percentiles_json(const stats::Percentiles& p) {
    if (p.count == 0) {
        return {{"mean_ms", nullptr}, {"p50_ms", nullptr}, {"p90_ms", nullptr},
                {"p99_ms", nullptr},  {"max_ms", nullptr}, {"count", 0}};
    }
    return {{"mean_ms", tokstress::to_millis(p.mean)}, {"p50_ms", tokstress::to_millis(p.p50)},
            {"p90_ms", tokstress::to_millis(p.p90)},   {"p99_ms", tokstress::to_millis(p.p99)},
            {"max_ms", tokstress::to_millis(p.max)},   {"count", p.count}};
}

}  // namespace

nlohmann::json bins_json(const std::vector<stats::HistogramBin>& bins) {
    nlohmann::json out = nlohmann::json::array();
    for (const auto& bin : bins) {
        out.push_back({bin.lo_ms, bin.hi_ms, bin.count});
    }
    return out;
}

nlohmann::json summary_json(const stats::RunSummary& summary, std::string_view extra_body) {
    nlohmann::json errors = nlohmann::json::object();
    for (const auto& [kind, count] : summary.errors_by_kind) {
        errors[std::string(to_string(kind))] = count;
    }

    nlohmann::json http_errors = nlohmann::json::object();
    for (const auto& [status, count] : summary.http_errors_by_status) {
        http_errors[std::to_string(status)] = count;
    }

    // Optional values serialize as JSON null: "not applicable", never a misleading 0 or 1.
    const auto opt = [](const std::optional<double>& v) -> nlohmann::json {
        return v ? nlohmann::json(*v) : nlohmann::json(nullptr);
    };

    return {
        {"schema_version", kSummarySchemaVersion},
        {"tokstress_version", summary.tokstress_version},
        {"platform", summary.platform},
        // The time the rates are over: the duration, or less if the run aborted.
        {"measured_s", tokstress::to_millis(summary.window) / 1000.0},
        {"total_requests", summary.total_requests},
        {"succeeded", summary.succeeded},
        {"truncated", summary.truncated},
        {"error_count", summary.error_count()},
        {"error_rate", summary.error_rate()},
        {"timed_out", summary.timed_out()},
        {"errors_by_kind", errors},
        {"http_errors_by_status", http_errors},
        {"seed", summary.seed},
        {"seed_random", summary.seed_random},
        {"extra_body", extra_body.empty() ? nlohmann::json(nullptr)
                                          : nlohmann::json::parse(extra_body, nullptr, false)},
        {"precise_timers", summary.precise_timers},
        {"client_saturated", summary.client_saturated()},
        {"retries", summary.retries},
        {"abort_reason",
         summary.abort_reason ? nlohmann::json(*summary.abort_reason) : nlohmann::json(nullptr)},
        {"redirect_location", summary.redirect_location ? nlohmann::json(*summary.redirect_location)
                                                        : nlohmann::json(nullptr)},
        {"successful_requests_per_s", summary.requests_per_s},
        {"attempted_requests_per_s", summary.attempted_per_s},
        {"output_tokens_per_s", summary.output_tokens_per_s},
        {"output_tokens_total", summary.output_tokens_total},
        {"prompt_tokens_total", summary.prompt_tokens_total},
        {"tokens_estimated", summary.tokens_estimated},
        {"mean_prompt_tokens", opt(summary.mean_prompt_tokens)},
        {"cache_reported", summary.cache_reported},
        {"mean_cached_prompt_tokens", opt(summary.mean_cached_prompt_tokens)},
        {"cached_prompt_share", opt(summary.cached_prompt_share)},
        {"prompts_seen_before", summary.prompts_seen_before()},
        {"mean_output_tokens", summary.mean_output_tokens},
        {"mean_max_output_tokens", opt(summary.mean_max_output_tokens)},
        {"finish_reasons",
         {{"stop", summary.finished_stop},
          {"length", summary.finished_length},
          {"other", summary.finished_other},
          {"unknown", summary.finished_unknown}}},
        {"goodput", opt(summary.goodput)},
        {"ttft", percentiles_json(summary.ttft)},
        {"tpot", percentiles_json(summary.tpot)},
        {"itl", percentiles_json(summary.itl)},
        {"itl_bins", bins_json(summary.itl_bins)},
        {"e2e", percentiles_json(summary.e2e)},
        {"schedule_delay", percentiles_json(summary.schedule_delay)},
        // Per request, connection_wait = pool_wait + connect_turn_wait; their percentiles do not
        // add up.
        {"connection_wait", percentiles_json(summary.connection_wait)},
        {"pool_wait", percentiles_json(summary.pool_wait)},
        {"connect_turn_wait", percentiles_json(summary.connect_turn_wait)},
        {"connection_waits", summary.connection_waits},
        {"prepare_waits",
         {{"count", summary.prepare_waits.count},
          {"total_ms", tokstress::to_millis(summary.prepare_waits.total)},
          {"longest_ms", tokstress::to_millis(summary.prepare_waits.longest)},
          {"worst_worker_blocked_share", summary.worst_worker_blocked_share}}},
    };
}

void JsonSummaryReporter::on_finish(const stats::RunSummary& summary,
                                    std::span<const stats::RequestRecord> /*records*/) {
    std::filesystem::create_directories(output_dir_);
    std::ofstream file(std::filesystem::path(output_dir_) / "summary.json");
    file << summary_json(summary, extra_body_).dump(2);
}

}  // namespace tokstress::report
