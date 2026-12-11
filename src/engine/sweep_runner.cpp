#include "tokstress/engine/sweep_runner.hpp"

#include <fmt/format.h>
#include <sys/resource.h>

#include <algorithm>
#include <filesystem>
#include <stdexcept>
#include <utility>
#include <variant>

#include "tokstress/engine/engine.hpp"

namespace tokstress::engine {

std::string_view to_string(SweepStop stop) noexcept {
    switch (stop) {
        case SweepStop::Completed:
            return "completed";
        case SweepStop::BelowGoodput:
            return "below_goodput";
        case SweepStop::Plateau:
            return "plateau";
        case SweepStop::ClientSaturated:
            return "client_saturated";
        case SweepStop::AllFailed:
            return "all_failed";
        case SweepStop::Aborted:
            return "aborted";
        case SweepStop::StartupFailed:
            return "startup_failed";
    }
    return "unknown";
}

std::string_view to_string(KneeBasis basis) noexcept {
    switch (basis) {
        case KneeBasis::Slo:
            return "slo";
        case KneeBasis::Throughput:
            return "throughput";
        case KneeBasis::None:
            return "none";
    }
    return "unknown";
}

bool SweepResult::failed() const noexcept {
    return stop == SweepStop::StartupFailed ||
           std::none_of(steps.begin(), steps.end(), [](const SweepStep& s) { return s.passed; });
}

std::string_view level_name(const RunConfig& base) noexcept {
    return base.mode == LoadMode::ClosedLoop ? "concurrency" : "rate";
}

std::vector<double> sweep_levels(const RunConfig& base) {
    auto levels = parse_sweep_levels(base.sweep.levels, base.mode);
    if (auto* error = std::get_if<std::string>(&levels)) {
        throw std::invalid_argument("--sweep: " + *error);
    }
    return std::get<std::vector<double>>(std::move(levels));
}

KneeBasis knee_basis(const RunConfig& base) noexcept {
    if (base.slo.any()) {
        return KneeBasis::Slo;
    }
    return base.sweep.plateau > 0.0 ? KneeBasis::Throughput : KneeBasis::None;
}

bool step_valid(const stats::RunSummary& summary) noexcept {
    return !summary.abort_reason && summary.succeeded > 0 && !summary.client_saturated();
}

RunConfig step_config(const RunConfig& base, std::span<const double> levels, std::size_t index) {
    RunConfig cfg = base;
    const double level = levels[index];
    const bool closed = base.mode == LoadMode::ClosedLoop;
    if (closed) {
        cfg.concurrency = static_cast<unsigned>(level);
    } else {
        cfg.rate_per_s = level;
    }
    if (base.seed) {
        cfg.seed = *base.seed + index;
    }
    // Zero-padded so that the directories sort in run order.
    const int width = levels.size() >= 100 ? 3 : 2;
    cfg.output_dir =
        (std::filesystem::path(base.output_dir) /
         fmt::format("step-{:0{}}-{}{}", index + 1, width, closed ? 'c' : 'r', format_level(level)))
            .string();
    cfg.sweep.levels.clear();
    return cfg;
}

bool step_passes(std::span<const SweepStep> steps, std::size_t i, const RunConfig& base) {
    const auto& summary = steps[i].summary;
    if (!step_valid(summary)) {
        return false;
    }
    switch (knee_basis(base)) {
        case KneeBasis::Slo:
            return summary.goodput && *summary.goodput >= base.sweep.min_goodput;
        case KneeBasis::Throughput:
            return i == 0 ||
                   summary.output_tokens_per_s >=
                       steps[i - 1].summary.output_tokens_per_s * (1.0 + base.sweep.plateau);
        case KneeBasis::None:
            return true;
    }
    return false;
}

std::optional<SweepStop> stop_after(std::span<const SweepStep> steps, const RunConfig& base) {
    const auto& step = steps.back();
    if (step.summary.abort_reason) {
        return SweepStop::Aborted;
    }
    if (step.summary.succeeded == 0) {
        return SweepStop::AllFailed;
    }
    if (step.summary.client_saturated()) {
        return SweepStop::ClientSaturated;
    }
    if (!step.passed) {
        // Valid but not passing: only a criterion can fail it.
        return knee_basis(base) == KneeBasis::Slo ? SweepStop::BelowGoodput : SweepStop::Plateau;
    }
    return std::nullopt;
}

void conclude(SweepResult& result) {
    result.knee.reset();
    result.all_passed = false;
    result.peak_throughput.reset();
    const auto& steps = result.steps;
    for (std::size_t i = 0; i < steps.size(); ++i) {
        if (step_valid(steps[i].summary) &&
            (!result.peak_throughput ||
             steps[i].summary.output_tokens_per_s >
                 steps[*result.peak_throughput].summary.output_tokens_per_s)) {
            result.peak_throughput = i;
        }
    }
    if (steps.empty() || result.basis == KneeBasis::None) {
        return;
    }
    switch (result.stop) {
        case SweepStop::Completed:
            // The knee lies above the highest level: naming that level would claim a limit that
            // was never seen.
            result.all_passed = true;
            return;
        case SweepStop::BelowGoodput:
        case SweepStop::Plateau:
        case SweepStop::AllFailed:
        case SweepStop::Aborted:
            // Past the knee: the server missed the criterion, failed or stopped responding.
            if (steps.size() >= 2 && steps[steps.size() - 2].passed) {
                result.knee = steps.size() - 2;
            }
            return;
        case SweepStop::ClientSaturated:
        case SweepStop::StartupFailed:
            return;  // the server's limit was not reached
    }
}

std::optional<std::string> open_file_warning(const RunConfig& base, double highest_level,
                                             std::uint64_t limit) {
    std::uint64_t connections = 0;
    if (base.mode == LoadMode::ClosedLoop) {
        connections = static_cast<std::uint64_t>(highest_level);
        if (base.max_connections != 0) {
            connections = std::min<std::uint64_t>(connections, base.max_connections);
        }
    } else if (base.max_connections != 0) {
        connections = base.max_connections;
    } else {
        return std::nullopt;  // depends on the server's latency
    }
    const std::uint64_t needed = connections + kOpenFileHeadroom;
    if (needed <= limit) {
        return std::nullopt;
    }
    const std::uint64_t suggested = (needed + 1023) / 1024 * 1024;
    return fmt::format(
        "the highest level ({} {}) needs about {} open files ({} connections), but the limit is "
        "{}; raise it with `ulimit -n {}` before the sweep, or connections will fail at that level",
        level_name(base), format_level(highest_level), needed, connections, limit, suggested);
}

std::optional<std::uint64_t> open_file_limit() {
    rlimit limit{};
    if (::getrlimit(RLIMIT_NOFILE, &limit) != 0 || limit.rlim_cur == RLIM_INFINITY) {
        return std::nullopt;
    }
    return static_cast<std::uint64_t>(limit.rlim_cur);
}

SweepRunner::SweepRunner(RunConfig base, RunStep run_step, OnStep on_step)
    : base_(std::move(base)),
      run_step_(std::move(run_step)),
      on_step_(std::move(on_step)),
      levels_(sweep_levels(base_)) {}

SweepResult SweepRunner::run() {
    SweepResult result;
    result.levels = levels_;
    result.basis = knee_basis(base_);
    for (std::size_t i = 0; i < levels_.size(); ++i) {
        const RunConfig cfg = step_config(base_, levels_, i);
        const StepInfo info{i, levels_.size(), levels_[i]};
        stats::RunSummary summary;
        try {
            summary = run_step_(cfg, info);
        } catch (const StartupError& e) {
            result.stop = SweepStop::StartupFailed;
            result.stop_detail = e.what();
            break;
        }
        result.steps.push_back(SweepStep{levels_[i], cfg.output_dir, std::move(summary), false});
        result.steps.back().passed = step_passes(result.steps, i, base_);
        const auto stop = stop_after(result.steps, base_);
        if (stop) {
            result.stop = *stop;
            result.stop_detail = result.steps.back().summary.abort_reason;
        }
        if (on_step_) {
            on_step_(result, info);
        }
        if (stop) {
            break;
        }
    }
    conclude(result);
    return result;
}

}  // namespace tokstress::engine
