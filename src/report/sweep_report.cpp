#include "tokstress/report/sweep_report.hpp"

#include <fmt/format.h>
#include <fmt/ranges.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <nlohmann/json.hpp>
#include <optional>
#include <stdexcept>
#include <vector>

#include "csv_field.hpp"
#include "saturation.hpp"
#include "summary_json.hpp"
#include "tokstress/report/failure_hint.hpp"

namespace tokstress::report {

namespace {

using engine::KneeBasis;
using engine::SweepResult;
using engine::SweepStep;
using engine::SweepStop;

/// Bump whenever a field of sweep.json is added, renamed, removed or changes meaning.
constexpr int kSweepSchemaVersion = 1;

[[nodiscard]] std::string_view mode_name(LoadMode mode) noexcept {
    switch (mode) {
        case LoadMode::ClosedLoop:
            return "closed_loop";
        case LoadMode::Poisson:
            return "poisson";
        case LoadMode::ConstantRate:
            return "constant_rate";
    }
    return "unknown";
}

/// 0.9 -> "90%", 0.05 -> "5%".
[[nodiscard]] std::string share(double fraction) {
    return fmt::format("{:g}%", fraction * 100.0);
}

[[nodiscard]] std::string ms_or_na(const stats::Percentiles& p, Duration value) {
    return p.count == 0 ? "n/a" : fmt::format("{:.1f}ms", tokstress::to_millis(value));
}

/// Output tok/s of step `i` relative to the previous step's, e.g. 0.18 for 18% more.
[[nodiscard]] std::optional<double> gain(const std::vector<SweepStep>& steps, std::size_t i) {
    if (i == 0 || steps[i - 1].summary.output_tokens_per_s <= 0.0) {
        return std::nullopt;
    }
    return steps[i].summary.output_tokens_per_s / steps[i - 1].summary.output_tokens_per_s - 1.0;
}

/// The goodput column, or the gain column when throughput is the criterion.
[[nodiscard]] std::string criterion_value(const SweepResult& result, std::size_t i) {
    if (result.basis == KneeBasis::Throughput) {
        const auto g = gain(result.steps, i);
        return g ? fmt::format("{:+.1f}%", *g * 100.0) : "n/a";
    }
    const auto& goodput = result.steps[i].summary.goodput;
    return goodput ? fmt::format("{:.1f}%", *goodput * 100.0) : "n/a";
}

/// Why step `i` passed or not.
[[nodiscard]] std::string verdict(const SweepResult& result, std::size_t i, const RunConfig& base) {
    const auto& step = result.steps[i];
    if (step.summary.abort_reason) {
        return "aborted";
    }
    if (step.summary.succeeded == 0) {
        return "all failed";
    }
    if (step.summary.client_saturated()) {
        return "client saturated";
    }
    if (step.passed) {
        return "passed";
    }
    return result.basis == KneeBasis::Slo ? "goodput < " + share(base.sweep.min_goodput)
                                          : "gain < " + share(base.sweep.plateau);
}

/// What saturated the client, when there is one cause (several: `merged_saturation_advice`).
[[nodiscard]] std::string saturation_cause(const stats::RunSummary& s) {
    std::vector<std::string> causes;
    if (s.sends_late()) {
        causes.push_back(fmt::format("requests were sent late: schedule delay p50 {:.2f}ms",
                                     tokstress::to_millis(s.schedule_delay.p50)));
    }
    if (s.waits_to_connect()) {
        causes.push_back(fmt::format("requests waited for their turn to connect: p50 {:.2f}ms",
                                     tokstress::to_millis(s.connect_turn_wait.p50)));
    }
    if (s.waits_for_preparation()) {
        causes.push_back(fmt::format("request preparation blocked a worker for {:.1f}% of the run",
                                     s.worst_worker_blocked_share * 100.0));
    }
    return causes.empty() ? std::string() : causes.front();
}

/// What to do about it, when there is one cause.
[[nodiscard]] std::string saturation_remedy(const stats::RunSummary& s, const RunConfig& base,
                                            Platform platform) {
    std::vector<std::string> remedies;
    if (s.sends_late()) {
        // On macOS, late sends in open loop without --precise-timers are usually timer slack (a
        // sleeping thread wakes about 1 ms late), not a busy client.
        const bool timer_slack = base.mode != LoadMode::ClosedLoop &&
                                 suggest_precise_timers(base.precise_timers, platform);
        const std::string lower = fmt::format("sweep lower --{} levels", engine::level_name(base));
        remedies.push_back(
            timer_slack
                ? fmt::format("rerun with --precise-timers (macOS timers wake about 1 ms late), "
                              "add --workers, or {}",
                              lower)
                : fmt::format("add --workers, {}, stop other processes competing for the CPU, or "
                              "run tokstress on another machine",
                              lower));
    }
    if (s.waits_to_connect()) {
        remedies.emplace_back("raise --connect-concurrency or lower the load");
    }
    if (s.waits_for_preparation()) {
        remedies.emplace_back("add --workers or use shorter prompts");
    }
    return remedies.empty() ? std::string() : remedies.front();
}

/// The level the sweep stopped at: the last recorded step, or the one that could not start.
[[nodiscard]] double stopped_level(const SweepResult& result) {
    if (result.stop == SweepStop::StartupFailed && result.steps.size() < result.levels.size()) {
        return result.levels[result.steps.size()];
    }
    return result.steps.empty() ? 0.0 : result.steps.back().level;
}

[[nodiscard]] std::string conclusion(const SweepResult& result, const RunConfig& base,
                                     Platform platform) {
    const std::string_view name = engine::level_name(base);
    std::string out;
    auto it = std::back_inserter(out);
    if (result.knee) {
        const auto& knee = result.steps[*result.knee];
        const double next = result.steps[*result.knee + 1].level;
        if (result.basis == KneeBasis::Slo) {
            fmt::format_to(it, "knee: {} {} (goodput {:.1f}% >= {})\n", name,
                           format_level(knee.level), knee.summary.goodput.value_or(0.0) * 100.0,
                           share(base.sweep.min_goodput));
        } else {
            fmt::format_to(it,
                           "throughput knee: {} {} (the last level that raised output tok/s by "
                           ">= {})\n",
                           name, format_level(knee.level), share(base.sweep.plateau));
        }
        fmt::format_to(it,
                       "the limit is between {} and {}: a sweep measures only the listed levels; "
                       "sweep that range with a finer list to narrow it down\n",
                       format_level(knee.level), format_level(next));
    } else if (result.all_passed) {
        const std::string highest = format_level(result.steps.back().level);
        if (result.basis == KneeBasis::Slo) {
            fmt::format_to(it,
                           "no knee found: every level met the SLO (highest tested: {}); rerun "
                           "with higher levels\n",
                           highest);
        } else {
            fmt::format_to(it,
                           "no knee found: output tok/s still grew by >= {} at every level "
                           "(highest tested: {}); rerun with higher levels\n",
                           share(base.sweep.plateau), highest);
        }
    } else if (result.stop == SweepStop::ClientSaturated &&
               saturation_cause_count(result.steps.back().summary) > 1) {
        const AdviceContext ctx{
            .sweep = true,
            .level_name = name,
            .precise_timers_help = base.mode != LoadMode::ClosedLoop &&
                                   suggest_precise_timers(base.precise_timers, platform)};
        fmt::format_to(it,
                       "no knee: tokstress could not keep up at {} {}, so the server's limit was "
                       "not reached. {}\n",
                       name, format_level(stopped_level(result)),
                       merged_saturation_advice(result.steps.back().summary, ctx));
    } else if (result.stop == SweepStop::ClientSaturated) {
        const auto& last = result.steps.back().summary;
        fmt::format_to(it,
                       "no knee: tokstress could not keep up at {} {} ({}), so the server's limit "
                       "was not reached; {}\n",
                       name, format_level(stopped_level(result)), saturation_cause(last),
                       saturation_remedy(last, base, platform));
    } else if (result.basis == KneeBasis::None) {
        fmt::format_to(it, "no knee: no SLO is set and --sweep-plateau is 0\n");
    } else {
        const std::string level = format_level(stopped_level(result));
        const std::string detail = result.stop_detail.value_or("");
        switch (result.stop) {
            case SweepStop::StartupFailed:
                fmt::format_to(it, "no knee: {} {} could not start (the error follows)\n", name,
                               level);
                break;
            case SweepStop::BelowGoodput:
                fmt::format_to(it,
                               "no knee: already the lowest level ({} {}) missed the SLO; rerun "
                               "with lower levels\n",
                               name, level);
                break;
            case SweepStop::Aborted:
            case SweepStop::AllFailed:
                if (result.stop == SweepStop::Aborted) {
                    fmt::format_to(it, "no knee: {} {} was aborted: {}\n", name, level, detail);
                } else {
                    fmt::format_to(it, "no knee: no request succeeded at {} {}\n", name, level);
                }
                if (const auto hint = not_found_hint(result.steps.back().summary, base.url)) {
                    fmt::format_to(it, "{}\n", *hint);
                }
                break;
            case SweepStop::Plateau:
            case SweepStop::Completed:
            case SweepStop::ClientSaturated:  // handled above
                fmt::format_to(it, "no knee\n");
                break;
        }
    }
    if (result.peak_throughput) {
        const auto& peak = result.steps[*result.peak_throughput];
        fmt::format_to(it, "peak throughput: {} {} ({:.1f} tok/s)\n", name,
                       format_level(peak.level), peak.summary.output_tokens_per_s);
    }
    return out;
}

[[nodiscard]] nlohmann::json step_ref(const SweepResult& result, std::optional<std::size_t> i) {
    if (!i) {
        return nullptr;
    }
    return {{"step", *i + 1}, {"level", result.steps[*i].level}};
}

}  // namespace

std::string format_sweep_step(const SweepResult& so_far, const RunConfig& base) {
    const std::size_t i = so_far.steps.size() - 1;
    const auto& step = so_far.steps[i];
    const auto& s = step.summary;
    std::string out;
    auto it = std::back_inserter(out);
    fmt::format_to(it,
                   "sweep [{}/{}] {} {}: {:.2f} req/s, {:.1f} tok/s, TTFT p99 {}, TPOT p50 {}, {} "
                   "{} -> {}\n",
                   i + 1, so_far.levels.size(), engine::level_name(base), format_level(step.level),
                   s.requests_per_s, s.output_tokens_per_s, ms_or_na(s.ttft, s.ttft.p99),
                   ms_or_na(s.tpot, s.tpot.p50),
                   so_far.basis == KneeBasis::Throughput ? "tok/s gain" : "goodput",
                   criterion_value(so_far, i), verdict(so_far, i, base));
    if (s.abort_reason) {
        fmt::format_to(it, "  note: aborted: {}\n", *s.abort_reason);
    }
    if (saturation_cause_count(s) > 1) {
        fmt::format_to(it,
                       "  note: client saturated: this level measures the client, not the server. "
                       "{}\n",
                       saturation_causes_text(s));
    } else if (s.client_saturated()) {
        fmt::format_to(it,
                       "  note: client saturated ({}): this level measures the client, not the "
                       "server\n",
                       saturation_cause(s));
    }
    if (s.prompts_seen_before()) {
        fmt::format_to(it,
                       "  note: most prompts were answered from the server's prompt cache, so "
                       "TTFT is optimistic\n");
    }
    if (s.tokens_estimated) {
        fmt::format_to(it, "  note: the server sent no usage; output tokens are estimated\n");
    }
    return out;
}

std::string format_sweep_table(const SweepResult& result, const RunConfig& base,
                               Platform platform) {
    const std::string_view name = engine::level_name(base);
    std::string out;
    auto it = std::back_inserter(out);
    fmt::format_to(it, "\n=== tokstress sweep: {} ===\n", name);
    switch (result.basis) {
        case KneeBasis::Slo:
            fmt::format_to(it, "criterion: goodput >= {} against the SLOs\n",
                           share(base.sweep.min_goodput));
            break;
        case KneeBasis::Throughput:
            fmt::format_to(it, "criterion: output tok/s grows by >= {} per level (no SLO set)\n",
                           share(base.sweep.plateau));
            break;
        case KneeBasis::None:
            fmt::format_to(it, "criterion: none (no SLO, --sweep-plateau 0): every level runs\n");
            break;
    }
    constexpr std::string_view kRow =
        "  {:>11} {:>8} {:>9} {:>9} {:>9} {:>9} {:>9} {:>9} {:>7} {:>8}  {}\n";
    fmt::format_to(it, kRow, name, "req/s", "tok/s", "TTFT p50", "TTFT p99", "TPOT p50", "ITL p99",
                   "E2E p50", "errors", result.basis == KneeBasis::Throughput ? "gain" : "goodput",
                   "result");
    for (std::size_t i = 0; i < result.steps.size(); ++i) {
        const auto& s = result.steps[i].summary;
        std::string mark = verdict(result, i, base);
        if (result.knee == i) {
            mark += "  <- knee";
        }
        if (result.peak_throughput == i) {
            mark += "  <- peak tok/s";
        }
        fmt::format_to(
            it, kRow, format_level(result.steps[i].level), fmt::format("{:.2f}", s.requests_per_s),
            fmt::format("{:.1f}", s.output_tokens_per_s), ms_or_na(s.ttft, s.ttft.p50),
            ms_or_na(s.ttft, s.ttft.p99), ms_or_na(s.tpot, s.tpot.p50), ms_or_na(s.itl, s.itl.p99),
            ms_or_na(s.e2e, s.e2e.p50), fmt::format("{:.1f}%", s.error_rate() * 100.0),
            criterion_value(result, i), mark);
    }
    std::size_t next = result.steps.size();
    if (result.stop == SweepStop::StartupFailed && next < result.levels.size()) {
        fmt::format_to(it, "  {:>11} could not start\n", format_level(result.levels[next]));
        ++next;
    }
    if (next < result.levels.size()) {
        std::string rest;
        for (std::size_t i = next; i < result.levels.size(); ++i) {
            rest += (rest.empty() ? "" : ", ") + format_level(result.levels[i]);
        }
        fmt::format_to(it, "  not run: {}\n", rest);
    }
    fmt::format_to(it, "stopped: {}\n", engine::to_string(result.stop));
    out += conclusion(result, base, platform);
    return out;
}

void write_sweep_files(const SweepResult& result, const RunConfig& base) {
    const auto opt_number = [](bool set, double value) -> nlohmann::json {
        return set ? nlohmann::json(value) : nlohmann::json(nullptr);
    };
    nlohmann::json steps = nlohmann::json::array();
    for (std::size_t i = 0; i < result.steps.size(); ++i) {
        const auto& step = result.steps[i];
        steps.push_back({{"step", i + 1},
                         {"level", step.level},
                         {"output_dir", step.output_dir},
                         {"passed", step.passed},
                         {"summary", summary_json(step.summary, base.extra_body)}});
    }
    const std::optional<double> next_level =
        result.knee ? std::optional<double>(result.steps[*result.knee + 1].level) : std::nullopt;
    const nlohmann::json doc = {
        {"schema_version", kSweepSchemaVersion},
        {"mode", mode_name(base.mode)},
        {"level_name", engine::level_name(base)},
        {"levels", result.levels},
        {"knee_basis", result.basis == KneeBasis::None ? nlohmann::json(nullptr)
                                                       : nlohmann::json(to_string(result.basis))},
        {"min_goodput", opt_number(result.basis == KneeBasis::Slo, base.sweep.min_goodput)},
        {"plateau", opt_number(result.basis == KneeBasis::Throughput, base.sweep.plateau)},
        {"stop_reason", engine::to_string(result.stop)},
        {"stop_detail",
         result.stop_detail ? nlohmann::json(*result.stop_detail) : nlohmann::json(nullptr)},
        {"knee", step_ref(result, result.knee)},
        {"next_level", opt_number(next_level.has_value(), next_level.value_or(0.0))},
        {"all_passed", result.all_passed},
        {"peak_throughput", step_ref(result, result.peak_throughput)},
        {"steps", steps},
    };

    const std::filesystem::path dir(base.output_dir);
    std::filesystem::create_directories(dir);
    std::ofstream json(dir / "sweep.json");
    json << doc.dump(2) << '\n';
    json.close();

    std::ofstream csv(dir / "sweep.csv");
    csv << "step,level,successful_requests_per_s,output_tokens_per_s,ttft_p50_ms,ttft_p99_ms,"
           "tpot_p50_ms,itl_p99_ms,e2e_p50_ms,error_rate,goodput,client_saturated,passed,"
           "output_dir\n";
    const auto millis = [](const stats::Percentiles& p, Duration value) {
        return p.count == 0 ? std::string() : fmt::format("{}", tokstress::to_millis(value));
    };
    for (std::size_t i = 0; i < result.steps.size(); ++i) {
        const auto& step = result.steps[i];
        const auto& s = step.summary;
        csv << i + 1 << ',' << format_level(step.level) << ',' << s.requests_per_s << ','
            << s.output_tokens_per_s << ',' << millis(s.ttft, s.ttft.p50) << ','
            << millis(s.ttft, s.ttft.p99) << ',' << millis(s.tpot, s.tpot.p50) << ','
            << millis(s.itl, s.itl.p99) << ',' << millis(s.e2e, s.e2e.p50) << ',' << s.error_rate()
            << ',' << (s.goodput ? fmt::format("{}", *s.goodput) : "") << ','
            << (s.client_saturated() ? 1 : 0) << ',' << (step.passed ? 1 : 0) << ','
            << csv_field(step.output_dir) << '\n';
    }
    csv.close();
    if (!json || !csv) {
        throw std::runtime_error("cannot write sweep.json and sweep.csv to " + dir.string());
    }
}

}  // namespace tokstress::report
