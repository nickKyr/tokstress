#include "tokstress/report/report_data.hpp"

#include <fmt/format.h>
#include <fmt/ranges.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <limits>
#include <map>
#include <string>
#include <vector>

#include "record_fields.hpp"
#include "summary_json.hpp"
#include "tokstress/report/failure_hint.hpp"
#include "tokstress/report/stdout_table_reporter.hpp"
#include "tokstress/report/sweep_report.hpp"
#include "tokstress/stats/log_bins.hpp"

namespace tokstress::report {

namespace {

using nlohmann::json;

/// Timeline and histogram values are rounded to 1 us: finer is noise, and the page stays small.
[[nodiscard]] double round_us(double ms) {
    return std::round(ms * 1000.0) / 1000.0;
}

[[nodiscard]] json ms_or_null(const stats::Percentiles& p, Duration value) {
    return p.count == 0 ? json(nullptr) : json(tokstress::to_millis(value));
}

[[nodiscard]] json optional_json(const std::optional<double>& value) {
    return value ? json(*value) : json(nullptr);
}

[[nodiscard]] double seconds(Duration d) {
    return tokstress::to_millis(d) / 1000.0;
}

// ---------------------------------------------------------------- timeline

/// Per-bucket histogram resolution: 32 bins per factor of 2, so a percentile read from it is
/// within 1.1% of the exact value.
constexpr int kTimelinePerOctave = 32;

/// The range of fine bin indexes one measure takes over the whole run.
struct BinRange {
    std::int32_t lo = std::numeric_limits<std::int32_t>::max();
    std::int32_t hi = std::numeric_limits<std::int32_t>::min();

    void add(double ms) {
        const auto i = stats::log_bin_index(ms, kTimelinePerOctave);
        lo = std::min(lo, i);
        hi = std::max(hi, i);
    }
    [[nodiscard]] std::size_t width() const {
        return hi < lo ? 0 : static_cast<std::size_t>(hi - lo + 1);
    }
};

/// One measure's histogram per bucket, allocated only for buckets with samples.
class BucketHistograms {
public:
    BucketHistograms(const BinRange& range, std::size_t buckets)
        : range_(range), counts_(buckets), samples_(buckets, 0) {}

    void add(std::size_t bucket, double ms) {
        auto& counts = counts_[bucket];
        if (counts.empty()) {
            counts.assign(range_.width(), 0);
        }
        const auto i = stats::log_bin_index(ms, kTimelinePerOctave);
        counts[static_cast<std::size_t>(i - range_.lo)]++;
        samples_[bucket]++;
    }

    [[nodiscard]] std::uint64_t samples(std::size_t bucket) const { return samples_[bucket]; }

    /// The `q` quantile (nearest rank) of a bucket, as the midpoint of its bin; null with fewer
    /// than `min_samples`.
    [[nodiscard]] json percentile(std::size_t bucket, double q, std::uint64_t min_samples) const {
        const std::uint64_t n = samples_[bucket];
        if (n == 0 || n < min_samples) {
            return nullptr;
        }
        const auto rank = std::max<std::uint64_t>(
            1, static_cast<std::uint64_t>(std::ceil(q * static_cast<double>(n))));
        std::uint64_t seen = 0;
        const auto& counts = counts_[bucket];
        for (std::size_t k = 0; k < counts.size(); ++k) {
            seen += counts[k];
            if (seen >= rank) {
                const auto i = range_.lo + static_cast<std::int32_t>(k);
                const double lo = stats::log_bin_edge(i, kTimelinePerOctave);
                const double hi = stats::log_bin_edge(i + 1, kTimelinePerOctave);
                return round_us((lo + hi) / 2.0);
            }
        }
        return nullptr;
    }

private:
    BinRange range_;
    std::vector<std::vector<std::uint32_t>> counts_;
    std::vector<std::uint64_t> samples_;
};

[[nodiscard]] json build_timeline(const RecordVisitor& visit, const RunConfig& config,
                                  const stats::RunSummary& summary) {
    // Pass 1: the span, and each measure's range of bins.
    std::uint64_t requests = 0;
    bool times_known = true;
    double first = std::numeric_limits<double>::infinity();
    double last = -std::numeric_limits<double>::infinity();
    BinRange ttft_range;
    BinRange e2e_range;
    BinRange tpot_range;
    visit([&](const ReportRecord& r) {
        ++requests;
        if (!r.t_ms) {
            times_known = false;
            return;
        }
        first = std::min(first, *r.t_ms);
        last = std::max({last, *r.t_ms, *r.sent_ms(), r.end_ms.value_or(*r.t_ms)});
        if (r.ttft_ms) {
            ttft_range.add(*r.ttft_ms);
        }
        if (r.e2e_ms) {
            e2e_range.add(*r.e2e_ms);
        }
        if (r.tpot_ms) {
            tpot_range.add(*r.tpot_ms);
        }
    });
    if (requests == 0) {
        return {{"reason", "no_requests"}};
    }
    if (!times_known) {
        return {{"reason", "no_times"}};  // results from before 0.5.0
    }

    const std::int64_t bucket_ms = timeline_bucket_ms(first, last, requests);
    const auto b = static_cast<double>(bucket_ms);
    const auto first_index = static_cast<std::int64_t>(std::floor(first / b));
    const auto last_index = static_cast<std::int64_t>(std::floor(last / b));
    const auto n = static_cast<std::size_t>(last_index - first_index + 1);
    const auto bucket_of = [&](double ms) {
        const auto i = static_cast<std::int64_t>(std::floor(ms / b)) - first_index;
        return static_cast<std::size_t>(
            std::clamp<std::int64_t>(i, 0, static_cast<std::int64_t>(n) - 1));
    };

    // Pass 2: fill the buckets.
    std::vector<std::uint64_t> scheduled(n, 0);
    std::vector<std::uint64_t> succeeded(n, 0);  // by completion
    std::vector<std::uint64_t> tokens(n, 0);     // of those, by completion
    std::vector<double> in_flight(n, 0.0);       // request-ms on the wire
    std::map<std::string, std::vector<std::uint64_t>> errors;
    BucketHistograms ttft(ttft_range, n);
    BucketHistograms e2e(e2e_range, n);
    BucketHistograms tpot(tpot_range, n);
    visit([&](const ReportRecord& r) {
        const std::size_t at = bucket_of(*r.t_ms);
        scheduled[at]++;
        if (r.ttft_ms) {
            ttft.add(at, *r.ttft_ms);
        }
        if (r.e2e_ms) {
            e2e.add(at, *r.e2e_ms);
        }
        if (r.tpot_ms) {
            tpot.add(at, *r.tpot_ms);
        }
        if (r.end_ms) {
            const std::size_t done = bucket_of(*r.end_ms);
            if (r.succeeded()) {
                succeeded[done]++;
                tokens[done] += r.output_tokens;
            } else if (r.error != ErrorKind::None) {
                auto& series = errors[std::string(to_string(r.error))];
                if (series.empty()) {
                    series.assign(n, 0);
                }
                series[done]++;
            }
        }
        // On the wire from sending to completion; a truncated request until the end.
        const double from = *r.sent_ms();
        const double to = r.end_ms.value_or(last);
        if (to > from) {
            for (std::size_t k = bucket_of(from); k <= bucket_of(to); ++k) {
                const double lo =
                    static_cast<double>(first_index + static_cast<std::int64_t>(k)) * b;
                in_flight[k] += std::min(to, lo + b) - std::max(from, lo);
            }
        }
    });

    const double bucket_s = b / 1000.0;
    json t_s = json::array();
    json requests_json = json::array();
    json samples_json = json::array();
    json ttft_p50 = json::array();
    json ttft_p90 = json::array();
    json ttft_p99 = json::array();
    json e2e_p50 = json::array();
    json e2e_p90 = json::array();
    json e2e_p99 = json::array();
    json tpot_p50 = json::array();
    json rps = json::array();
    json tps = json::array();
    json flight = json::array();
    for (std::size_t k = 0; k < n; ++k) {
        t_s.push_back(
            static_cast<double>((first_index + static_cast<std::int64_t>(k)) * bucket_ms) / 1000.0);
        requests_json.push_back(scheduled[k]);
        samples_json.push_back(ttft.samples(k));
        ttft_p50.push_back(ttft.percentile(k, 0.50, 1));
        ttft_p90.push_back(ttft.percentile(k, 0.90, kP90MinSamples));
        ttft_p99.push_back(ttft.percentile(k, 0.99, kP99MinSamples));
        e2e_p50.push_back(e2e.percentile(k, 0.50, 1));
        e2e_p90.push_back(e2e.percentile(k, 0.90, kP90MinSamples));
        e2e_p99.push_back(e2e.percentile(k, 0.99, kP99MinSamples));
        tpot_p50.push_back(tpot.percentile(k, 0.50, 1));
        rps.push_back(round_us(static_cast<double>(succeeded[k]) / bucket_s));
        tps.push_back(round_us(static_cast<double>(tokens[k]) / bucket_s));
        flight.push_back(round_us(in_flight[k] / b));
    }
    json errors_json = json::object();
    for (const auto& [kind, series] : errors) {
        errors_json[kind] = series;
    }
    const bool aborted = summary.abort_reason.has_value() && summary.window > Duration::zero();
    return {
        {"bucket_s", bucket_s},
        {"start_s", static_cast<double>(first_index * bucket_ms) / 1000.0},
        {"end_s", round_us(last) / 1000.0},
        {"warmup_end_s", 0.0},
        {"measure_end_s", seconds(config.duration)},
        {"abort_s", aborted ? json(seconds(summary.window)) : json(nullptr)},
        {"t_s", t_s},
        {"requests", requests_json},
        {"latency_samples", samples_json},
        {"ttft_p50_ms", ttft_p50},
        {"ttft_p90_ms", ttft_p90},
        {"ttft_p99_ms", ttft_p99},
        {"e2e_p50_ms", e2e_p50},
        {"e2e_p90_ms", e2e_p90},
        {"e2e_p99_ms", e2e_p99},
        {"tpot_p50_ms", tpot_p50},
        {"successful_rps", rps},
        {"output_tps", tps},
        {"in_flight", flight},
        {"errors", errors_json},
    };
}

// ---------------------------------------------------------------- the rest of a run's page

[[nodiscard]] json distribution(const std::optional<stats::LogBinner>& binner,
                                const stats::Percentiles& p) {
    json bins = nullptr;
    if (binner) {
        bins = bins_json(binner->bins());
    }
    return {{"bins", bins},
            {"count", p.count},
            {"p50_ms", ms_or_null(p, p.p50)},
            {"p90_ms", ms_or_null(p, p.p90)},
            {"p99_ms", ms_or_null(p, p.p99)}};
}

[[nodiscard]] json run_json(const RunConfig& config, const stats::RunSummary& summary,
                            const std::optional<SweepStepLink>& sweep_step) {
    const bool closed = config.mode == LoadMode::ClosedLoop;
    const auto slo_ms = [](const std::optional<Duration>& d) {
        return d ? json(tokstress::to_millis(*d)) : json(nullptr);
    };
    json step = nullptr;
    if (sweep_step) {
        step = {{"step", sweep_step->step},
                {"level", sweep_step->level},
                {"sweep_page", sweep_step->sweep_page}};
    }
    const auto text_or_null = [](const std::string& s) {
        return s.empty() ? json(nullptr) : json(s);
    };
    return {
        {"tokstress_version", text_or_null(summary.tokstress_version)},
        {"platform", text_or_null(summary.platform)},
        {"url", config.url},
        {"model", config.model},
        {"backend", to_string(config.backend)},
        {"mode", to_string(config.mode)},
        {"concurrency", closed ? json(config.concurrency) : json(nullptr)},
        {"rate_per_s", closed ? json(nullptr) : json(config.rate_per_s)},
        {"duration_s", seconds(config.duration)},
        {"warmup_s", seconds(config.warmup)},
        {"workers", config.workers == 0 ? json(nullptr) : json(config.workers)},
        // A string: seeds use all 64 bits, and JavaScript numbers keep only 53.
        {"seed", std::to_string(summary.seed)},
        {"seed_random", summary.seed_random},
        {"slo",
         {{"ttft_ms", slo_ms(config.slo.ttft)},
          {"tpot_ms", slo_ms(config.slo.tpot)},
          {"e2e_ms", slo_ms(config.slo.e2e)}}},
        {"sweep_step", step},
    };
}

[[nodiscard]] json verdict_json(const RunConfig& config, const stats::RunSummary& summary,
                                Platform platform) {
    json out = json::array();
    const auto add = [&out](std::string_view level, const std::string& text) {
        out.push_back({{"level", level}, {"text", text}});
    };
    if (summary.abort_reason) {
        add("warning", "aborted: " + *summary.abort_reason + "; results are partial");
    }
    for (const auto& notice : summary_notices(summary, platform)) {
        add(notice.level == SummaryNotice::Level::Warning ? "warning" : "note", notice.text);
    }
    if (const auto hint = not_found_hint(summary, config.url)) {
        add("note", *hint);
    }
    // Not a warning about the data: about the server, but easy to miss in a tile. The same
    // threshold a sweep passes a level on.
    if (summary.goodput && *summary.goodput < config.sweep.min_goodput) {
        std::vector<std::string> slos;
        const auto add_slo = [&slos](std::string_view name, const std::optional<Duration>& d) {
            if (d) {
                slos.push_back(fmt::format("{} {:g} ms", name, tokstress::to_millis(*d)));
            }
        };
        add_slo("TTFT", config.slo.ttft);
        add_slo("TPOT", config.slo.tpot);
        add_slo("E2E", config.slo.e2e);
        add("note", fmt::format("{:.1f}% of requests missed an SLO ({}): goodput {:.2f}% is below "
                                "{:g}%",
                                (1.0 - *summary.goodput) * 100.0, fmt::join(slos, ", "),
                                *summary.goodput * 100.0, config.sweep.min_goodput * 100.0));
    }
    if (summary.tokens_estimated) {
        add("note",
            "the server sent no usage for some requests: their output tokens are counted from the "
            "stream, so tok/s is an estimate");
    }
    return out;
}

[[nodiscard]] json headline_json(const stats::RunSummary& s) {
    return {
        {"successful_rps", s.requests_per_s},
        {"output_tps", s.output_tokens_per_s},
        {"output_tps_estimated", s.tokens_estimated},
        {"ttft_p50_ms", ms_or_null(s.ttft, s.ttft.p50)},
        {"ttft_p99_ms", ms_or_null(s.ttft, s.ttft.p99)},
        {"tpot_p50_ms", ms_or_null(s.tpot, s.tpot.p50)},
        {"goodput", optional_json(s.goodput)},
        {"error_rate", s.error_rate()},
        {"cached_prompt_share", optional_json(s.cached_prompt_share)},
    };
}

[[nodiscard]] json outcomes_json(const stats::RunSummary& s) {
    json errors = json::object();
    for (const auto& [kind, count] : s.errors_by_kind) {
        errors[std::string(to_string(kind))] = count;
    }
    json statuses = json::object();
    for (const auto& [status, count] : s.http_errors_by_status) {
        statuses[std::to_string(status)] = count;
    }
    return {
        {"total", s.total_requests},
        {"succeeded", s.succeeded},
        {"truncated", s.truncated},
        {"timed_out", s.timed_out()},
        {"retries", s.retries},
        {"errors_by_kind", errors},
        {"http_errors_by_status", statuses},
        {"finish_reasons",
         {{"stop", s.finished_stop},
          {"length", s.finished_length},
          {"other", s.finished_other},
          {"unknown", s.finished_unknown}}},
    };
}

[[nodiscard]] json client_health_json(const stats::RunSummary& s) {
    return {
        {"schedule_delay",
         {{"p50_ms", ms_or_null(s.schedule_delay, s.schedule_delay.p50)},
          {"p99_ms", ms_or_null(s.schedule_delay, s.schedule_delay.p99)},
          {"status", s.sends_late() ? "saturated" : "ok"}}},
        {"connection_wait",
         {{"p50_ms", ms_or_null(s.connection_wait, s.connection_wait.p50)},
          {"p99_ms", ms_or_null(s.connection_wait, s.connection_wait.p99)},
          {"pool_p50_ms", ms_or_null(s.pool_wait, s.pool_wait.p50)},
          {"waits", s.connection_waits},
          {"status", s.waits_for_free_connection() ? "note" : "ok"}}},
        {"connect_turn_wait",
         {{"p50_ms", ms_or_null(s.connect_turn_wait, s.connect_turn_wait.p50)},
          {"p99_ms", ms_or_null(s.connect_turn_wait, s.connect_turn_wait.p99)},
          {"status", s.waits_to_connect() ? "saturated" : "ok"}}},
        {"prepare_waits",
         {{"count", s.prepare_waits.count},
          {"total_ms", tokstress::to_millis(s.prepare_waits.total)},
          {"longest_ms", tokstress::to_millis(s.prepare_waits.longest)},
          {"worst_worker_blocked_share", s.worst_worker_blocked_share},
          {"status", s.waits_for_preparation() ? "saturated" : "ok"}}},
    };
}

[[nodiscard]] json page_header(std::string_view kind, const PageInfo& page) {
    return {{"report_schema_version", kReportSchemaVersion},
            {"kind", kind},
            {"generated_at", page.generated_at},
            {"generator", page.generator}};
}

/// One line per element, without the empty last one.
[[nodiscard]] json lines(const std::string& text) {
    json out = json::array();
    std::size_t start = 0;
    while (start < text.size()) {
        const auto end = text.find('\n', start);
        out.push_back(
            text.substr(start, end == std::string::npos ? std::string::npos : end - start));
        if (end == std::string::npos) {
            break;
        }
        start = end + 1;
    }
    return out;
}

}  // namespace

std::int64_t timeline_bucket_ms(double first_ms, double last_ms, std::uint64_t requests) {
    const auto count = [first_ms, last_ms](std::int64_t b) {
        const auto d = static_cast<double>(b);
        return static_cast<std::int64_t>(std::floor(last_ms / d)) -
               static_cast<std::int64_t>(std::floor(first_ms / d)) + 1;
    };
    // The sizes allowed for this span, smallest first.
    constexpr std::array<std::int64_t, 16> kSizes{
        100,    200,    500,     1'000,   2'000,   5'000,     10'000,    20'000,
        30'000, 60'000, 120'000, 300'000, 600'000, 1'200'000, 1'800'000, 3'600'000};
    const bool long_span = last_ms - first_ms >= 20'000.0;
    const auto allowed = [&](std::int64_t b) {
        return count(b) <= kMaxBuckets && (!long_span || b >= 1'000);
    };
    std::vector<std::int64_t> sizes;
    for (const std::int64_t b : kSizes) {
        if (allowed(b)) {
            sizes.push_back(b);
        }
    }
    // Up to a bucket as long as the whole span. (Not "until one bucket": a span that starts before
    // the window, in the warm-up, always straddles its start.)
    const double span = std::max(last_ms - first_ms, 1.0);
    for (std::int64_t b = kSizes.back() * 2;
         sizes.empty() || static_cast<double>(sizes.back()) < span; b *= 2) {
        if (allowed(b)) {
            sizes.push_back(b);
        }
    }
    const auto enough = std::find_if(sizes.begin(), sizes.end(), [&](std::int64_t b) {
        return static_cast<double>(requests) / static_cast<double>(count(b)) >=
               static_cast<double>(kRequestsPerBucket);
    });
    if (enough != sizes.end() && count(*enough) >= kMinBuckets) {
        return *enough;
    }
    // Too few requests for 20 per bucket over 10 buckets: keep 10 points, with fewer requests each.
    std::int64_t best = sizes.front();
    for (const std::int64_t b : sizes) {
        if (count(b) >= kMinBuckets) {
            best = b;
        }
    }
    return best;
}

ReportRecord to_report_record(const stats::RequestRecord& record, TimePoint window_start) {
    // The same values raw.jsonl writes (record_fields.hpp).
    const RecordContext ctx{window_start};
    ReportRecord r;
    if (const auto t = millis_since_window_start(record.scheduled, ctx);
        std::holds_alternative<double>(t)) {
        r.t_ms = std::get<double>(t);
    }
    if (const auto t = millis_since_window_start(record.completed, ctx);
        std::holds_alternative<double>(t)) {
        r.end_ms = std::get<double>(t);
    }
    r.schedule_delay_ms = tokstress::to_millis(record.schedule_delay());
    r.connection_wait_ms = tokstress::to_millis(record.connection_wait);
    r.warmup = record.warmup;
    r.truncated = record.truncated;
    r.error = record.error;
    if (const auto t = record.ttft()) {
        r.ttft_ms = tokstress::to_millis(*t);
    }
    if (const auto t = record.tpot()) {
        r.tpot_ms = tokstress::to_millis(*t);
    }
    if (const auto t = record.e2e()) {
        r.e2e_ms = tokstress::to_millis(*t);
    }
    r.output_tokens = record.output_tokens;
    return r;
}

RecordVisitor visit_records(std::span<const stats::RequestRecord> records, TimePoint window_start) {
    return [records, window_start](const std::function<void(const ReportRecord&)>& fn) {
        for (const auto& record : records) {
            fn(to_report_record(record, window_start));
        }
    };
}

nlohmann::json build_run_report(const RunReportInput& input) {
    const auto& summary = input.summary;
    json timeline = {{"reason", "no_records"}};
    std::optional<stats::LogBinner> ttft;
    std::optional<stats::LogBinner> tpot;
    std::optional<stats::LogBinner> e2e;
    if (input.records) {
        timeline = build_timeline(input.records, input.config, summary);
        ttft.emplace();
        tpot.emplace();
        e2e.emplace();
        // The distributions are of measured requests, as in the summary.
        input.records([&](const ReportRecord& r) {
            if (r.warmup) {
                return;
            }
            if (r.ttft_ms) {
                ttft->add(*r.ttft_ms);
            }
            if (r.tpot_ms) {
                tpot->add(*r.tpot_ms);
            }
            if (r.e2e_ms) {
                e2e->add(*r.e2e_ms);
            }
        });
    }
    // ITL has no per-request values: its bins come from the merged histogram, via summary.json.
    // Results from before 0.5.0 have its percentiles but no bins.
    json itl = distribution(std::nullopt, summary.itl);
    if (!summary.itl_bins.empty() || summary.itl.count == 0) {
        itl["bins"] = bins_json(summary.itl_bins);
    }

    json out = page_header("run", input.page);
    out["run"] = run_json(input.config, summary, input.sweep_step);
    out["verdict"] = verdict_json(input.config, summary, input.page.platform);
    out["headline"] = headline_json(summary);
    out["timeline"] = timeline;
    out["distributions"] = {{"ttft", distribution(ttft, summary.ttft)},
                            {"tpot", distribution(tpot, summary.tpot)},
                            {"e2e", distribution(e2e, summary.e2e)},
                            {"itl", itl}};
    out["outcomes"] = outcomes_json(summary);
    out["client_health"] = client_health_json(summary);
    out["config_toml"] = input.config_toml.empty() ? json(nullptr) : json(input.config_toml);
    return out;
}

nlohmann::json build_sweep_report(const engine::SweepResult& result, const RunConfig& base,
                                  std::string_view config_toml, const PageInfo& page,
                                  bool complete) {
    bool doubling = result.levels.size() > 1;
    for (std::size_t i = 1; i < result.levels.size(); ++i) {
        doubling = doubling && result.levels[i] == 2.0 * result.levels[i - 1];
    }
    json steps = json::array();
    for (std::size_t i = 0; i < result.steps.size(); ++i) {
        const auto& step = result.steps[i];
        const auto& s = step.summary;
        const auto dir = std::filesystem::path(step.output_dir).filename().string();
        steps.push_back({
            {"level", step.level},
            {"successful_rps", s.requests_per_s},
            {"output_tps", s.output_tokens_per_s},
            {"ttft_p50_ms", ms_or_null(s.ttft, s.ttft.p50)},
            {"ttft_p99_ms", ms_or_null(s.ttft, s.ttft.p99)},
            {"tpot_p50_ms", ms_or_null(s.tpot, s.tpot.p50)},
            {"error_rate", s.error_rate()},
            {"goodput", optional_json(s.goodput)},
            {"passed", step.passed},
            {"client_saturated", s.client_saturated()},
            {"verdict", sweep_step_verdict(result, i, base)},
            {"page", dir + "/report.html"},
        });
    }
    const auto index_or_null = [](const std::optional<std::size_t>& i) {
        return i ? json(*i) : json(nullptr);
    };
    json conclusion = complete
                          ? lines(sweep_conclusion(result, base, page.platform))
                          : json::array({fmt::format("sweep incomplete: {} of {} levels run",
                                                     result.steps.size(), result.levels.size())});

    stats::RunSummary first_summary;  // the header's version and platform, from the first level
    if (!result.steps.empty()) {
        first_summary = result.steps.front().summary;
    }
    json out = page_header("sweep", page);
    out["run"] = run_json(base, first_summary, std::nullopt);
    // The sweep's seed, from which each level's is derived (base + level index), not the first
    // level's.
    out["run"]["seed"] = base.seed ? json(std::to_string(*base.seed)) : json(nullptr);
    out["run"]["seed_random"] = base.seed_random;
    out["sweep"] = {
        {"level_name", engine::level_name(base)},
        {"levels", result.levels},
        {"log_x", doubling},
        {"knee_basis",
         result.basis == engine::KneeBasis::None ? json(nullptr) : json(to_string(result.basis))},
        {"min_goodput",
         result.basis == engine::KneeBasis::Slo ? json(base.sweep.min_goodput) : json(nullptr)},
        {"plateau",
         result.basis == engine::KneeBasis::Throughput ? json(base.sweep.plateau) : json(nullptr)},
        {"stop_reason", complete ? json(engine::to_string(result.stop)) : json(nullptr)},
        {"complete", complete},
        {"conclusion", conclusion},
        {"knee", complete ? index_or_null(result.knee) : json(nullptr)},
        {"peak_throughput", complete ? index_or_null(result.peak_throughput) : json(nullptr)},
        {"steps", steps},
    };
    out["config_toml"] = config_toml.empty() ? json(nullptr) : json(config_toml);
    return out;
}

}  // namespace tokstress::report
