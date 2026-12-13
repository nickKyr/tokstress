#pragma once

#include <fmt/format.h>
#include <fmt/ranges.h>

#include <array>
#include <string>
#include <string_view>
#include <vector>

#include "tokstress/stats/summary.hpp"

namespace tokstress::report {

/// What to say when `RunSummary::client_saturated()` has more than one cause: every cause, then
/// one list of remedies in which each appears once, in the order of `Remedy`. A single cause keeps
/// its own wording, written by the caller.
enum class Remedy {
    MoreWorkers,
    PreciseTimers,  ///< macOS only, for late sends that preparation did not cause
    LowerLoad,
    ConnectConcurrency,
    ShorterPrompts,
    FewerProcesses,
    AnotherMachine,
};

/// Where the advice is printed: a run's summary, or a sweep (whose load is its levels).
struct AdviceContext {
    bool sweep = false;
    std::string_view level_name{};  ///< sweep only: "concurrency" or "rate"
    /// --precise-timers could fix late sends (macOS, not on yet; for a sweep, open loop).
    bool precise_timers_help = false;
};

[[nodiscard]] inline int saturation_cause_count(const stats::RunSummary& s) noexcept {
    return (s.sends_late() ? 1 : 0) + (s.waits_to_connect() ? 1 : 0) +
           (s.waits_for_preparation() ? 1 : 0);
}

[[nodiscard]] inline std::vector<Remedy> saturation_remedies(const stats::RunSummary& s,
                                                             const AdviceContext& ctx) {
    std::array<bool, 7> wanted{};
    const auto want = [&wanted](Remedy r) { wanted[static_cast<std::size_t>(r)] = true; };
    if (s.sends_late()) {
        want(Remedy::MoreWorkers);
        want(Remedy::LowerLoad);
        // Late sends that waiting for preparation explains are not timer slack.
        if (ctx.precise_timers_help && !s.waits_for_preparation()) {
            want(Remedy::PreciseTimers);
        } else {
            want(Remedy::FewerProcesses);
            if (ctx.sweep) {
                want(Remedy::AnotherMachine);
            }
        }
    }
    if (s.waits_to_connect()) {
        want(Remedy::ConnectConcurrency);
        want(Remedy::LowerLoad);
    }
    if (s.waits_for_preparation()) {
        want(Remedy::MoreWorkers);
        want(Remedy::ShorterPrompts);
    }
    std::vector<Remedy> out;
    for (std::size_t i = 0; i < wanted.size(); ++i) {
        if (wanted[i]) {
            out.push_back(static_cast<Remedy>(i));
        }
    }
    return out;
}

[[nodiscard]] inline std::string remedy_text(Remedy r, const stats::RunSummary& s,
                                             const AdviceContext& ctx) {
    switch (r) {
        case Remedy::MoreWorkers:
            return "more --workers";
        case Remedy::PreciseTimers:
            return ctx.sweep ? "--precise-timers (macOS timers wake about 1 ms late)"
                             : "--precise-timers if the client is mostly idle (macOS timers wake "
                               "~1 ms late)";
        case Remedy::LowerLoad:
            if (ctx.sweep) {
                return fmt::format("sweeping lower --{} levels", ctx.level_name);
            }
            return s.sends_late() ? "a lower --rate" : "a lower load";
        case Remedy::ConnectConcurrency:
            return "a higher --connect-concurrency";
        case Remedy::ShorterPrompts:
            return "shorter prompts";
        case Remedy::FewerProcesses:
            return "fewer other processes competing for the CPU";
        case Remedy::AnotherMachine:
            return "running tokstress on another machine";
    }
    return {};
}

/// "Causes: late sends (schedule delay p50 1.50 ms), request preparation (...)."
[[nodiscard]] inline std::string saturation_causes_text(const stats::RunSummary& s) {
    std::vector<std::string> causes;
    if (s.sends_late()) {
        causes.push_back(fmt::format("late sends (schedule delay p50 {:.2f} ms)",
                                     tokstress::to_millis(s.schedule_delay.p50)));
    }
    if (s.waits_to_connect()) {
        causes.push_back(fmt::format("waiting to connect (p50 {:.2f} ms for a turn)",
                                     tokstress::to_millis(s.connect_turn_wait.p50)));
    }
    if (s.waits_for_preparation()) {
        causes.push_back(
            fmt::format("request preparation (a worker blocked for {:.1f}% of the run)",
                        s.worst_worker_blocked_share * 100.0));
    }
    return fmt::format("Causes: {}.", fmt::join(causes, ", "));
}

/// The causes, then "Try: more --workers, a lower --rate, shorter prompts."
[[nodiscard]] inline std::string merged_saturation_advice(const stats::RunSummary& s,
                                                          const AdviceContext& ctx) {
    std::vector<std::string> remedies;
    for (const Remedy r : saturation_remedies(s, ctx)) {
        remedies.push_back(remedy_text(r, s, ctx));
    }
    return fmt::format("{} Try: {}.", saturation_causes_text(s), fmt::join(remedies, ", "));
}

}  // namespace tokstress::report
