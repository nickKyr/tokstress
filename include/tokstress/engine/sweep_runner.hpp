#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "tokstress/config.hpp"
#include "tokstress/stats/summary.hpp"

// Sweep mode (docs/design.md 2.11): one complete run per load level, from low to high, stopping at
// the knee. The runs themselves are ordinary `Engine::run()`s; this file only derives each step's
// configuration, decides whether to continue and picks the knee.

namespace tokstress::engine {

/// A step's place in the sweep.
struct StepInfo {
    std::size_t index = 0;  ///< 0-based
    std::size_t count = 0;  ///< levels planned
    double level = 0.0;     ///< concurrency or rate
};

/// Why a sweep ended.
enum class SweepStop {
    Completed,        ///< every level ran
    BelowGoodput,     ///< with an SLO: goodput fell below --sweep-min-goodput
    Plateau,          ///< without one: output tok/s grew less than --sweep-plateau
    ClientSaturated,  ///< tokstress itself fell behind: higher levels would measure the client
    AllFailed,        ///< no request of the step succeeded
    Aborted,          ///< the step was aborted (--abort-after): the server stopped responding
    StartupFailed,    ///< the step could not start (StartupError); it is not recorded
};

/// "completed", "below_goodput", ...: the names in sweep.json.
[[nodiscard]] std::string_view to_string(SweepStop stop) noexcept;

/// What the knee is judged by: goodput against the SLOs, the throughput gain, or nothing.
enum class KneeBasis { Slo, Throughput, None };

/// "slo", "throughput", "none".
[[nodiscard]] std::string_view to_string(KneeBasis basis) noexcept;

struct SweepStep {
    double level = 0.0;
    std::string output_dir;  ///< where the step's summary.json, raw.jsonl, ... are
    stats::RunSummary summary;
    bool passed = false;  ///< met the criterion (`step_passes`)
};

struct SweepResult {
    std::vector<double> levels;    ///< every planned level
    std::vector<SweepStep> steps;  ///< the steps that ran, in order
    SweepStop stop = SweepStop::Completed;
    std::optional<std::string> stop_detail;  ///< the StartupError or abort message
    KneeBasis basis = KneeBasis::None;
    std::optional<std::size_t> knee;  ///< index into `steps`
    /// Every level met the criterion: the knee lies above the highest one.
    bool all_passed = false;
    std::optional<std::size_t> peak_throughput;  ///< the valid step with the most output tok/s

    /// Exit code 1: a step could not start, or no step met the criterion.
    [[nodiscard]] bool failed() const noexcept;
};

/// Open files kept free for other uses than connections (output files, stdio, DNS).
inline constexpr std::uint64_t kOpenFileHeadroom = 64;

/// "concurrency" in closed loop, else "rate".
[[nodiscard]] std::string_view level_name(const RunConfig& base) noexcept;

/// The levels of `base.sweep`; throws `std::invalid_argument` if they are invalid, which
/// `validate()` reports first.
[[nodiscard]] std::vector<double> sweep_levels(const RunConfig& base);

/// `Slo` if any SLO is set, else `Throughput` unless `--sweep-plateau` is 0.
[[nodiscard]] KneeBasis knee_basis(const RunConfig& base) noexcept;

/// The step measured the server: not aborted, a request succeeded, the client kept up.
[[nodiscard]] bool step_valid(const stats::RunSummary& summary) noexcept;

/// The configuration of step `index`: the level as --concurrency or --rate, the seed
/// `base.seed + index` (so that no step resends another's prompts), output in
/// `<output_dir>/step-<NN>-<c|r><level>`, and no sweep.
[[nodiscard]] RunConfig step_config(const RunConfig& base, std::span<const double> levels,
                                    std::size_t index);

/// Whether `steps[i]` meets the criterion: valid, and with an SLO goodput >= min_goodput; without
/// one, output tok/s >= (1 + plateau) x the previous step's (the first step needs only be valid).
[[nodiscard]] bool step_passes(std::span<const SweepStep> steps, std::size_t i,
                               const RunConfig& base);

/// Whether the sweep stops after the last of `steps` (whose `passed` is set), and why; nullopt ==
/// run the next level.
[[nodiscard]] std::optional<SweepStop> stop_after(std::span<const SweepStep> steps,
                                                  const RunConfig& base);

/// Fills `knee`, `all_passed` and `peak_throughput` of a sweep whose `steps`, `stop` and `basis`
/// are set.
void conclude(SweepResult& result);

/// A warning if the highest level needs more open files than `limit`: in closed loop one
/// connection per in-flight request, capped by --max-connections; in open loop
/// --max-connections, else nothing (not known in advance). Plus `kOpenFileHeadroom`.
[[nodiscard]] std::optional<std::string> open_file_warning(const RunConfig& base,
                                                           double highest_level,
                                                           std::uint64_t limit);

/// The soft RLIMIT_NOFILE; nullopt if unlimited or unknown.
[[nodiscard]] std::optional<std::uint64_t> open_file_limit();

/// Runs a sweep: `run_step` once per level, until a stop rule fires.
class SweepRunner {
public:
    /// Runs one step to completion and returns its summary; may throw `StartupError`. The CLI's
    /// writes config.toml and runs an `Engine` with the per-run reporters; tests return canned
    /// summaries.
    using RunStep = std::function<stats::RunSummary(const RunConfig&, const StepInfo&)>;
    /// Called after each recorded step with the result so far (`stop` set if it is the last).
    using OnStep = std::function<void(const SweepResult&, const StepInfo&)>;

    /// `base` has passed `validate()` and has a sweep; throws `std::invalid_argument` otherwise.
    SweepRunner(RunConfig base, RunStep run_step, OnStep on_step = {});

    [[nodiscard]] const std::vector<double>& levels() const noexcept { return levels_; }

    [[nodiscard]] SweepResult run();

private:
    RunConfig base_;
    RunStep run_step_;
    OnStep on_step_;
    std::vector<double> levels_;
};

}  // namespace tokstress::engine
