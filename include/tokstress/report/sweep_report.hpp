#pragma once

#include <string>

#include "tokstress/config.hpp"
#include "tokstress/engine/sweep_runner.hpp"
#include "tokstress/report/platform.hpp"

namespace tokstress::report {

/// The line printed after each sweep step, for the last step of `so_far`: its level, req/s, tok/s,
/// TTFT p99, TPOT p50, goodput (or the tok/s gain), whether it passed, and notes for warnings
/// (aborted, client saturated, prompts seen before, estimated tokens). Pure.
[[nodiscard]] std::string format_sweep_step(const engine::SweepResult& so_far,
                                            const RunConfig& base);

/// The table of all steps with the knee and the throughput peak marked, then the conclusion: the
/// knee and the range the real limit lies in, or why there is none. Pure. `platform` decides the
/// advice for a saturated client (see `suggest_precise_timers`).
[[nodiscard]] std::string format_sweep_table(const engine::SweepResult& result,
                                             const RunConfig& base, Platform platform = kPlatform);

/// Why step `i` of `result` passed or not: "passed", "aborted", "client saturated", "goodput <
/// 90%"...
[[nodiscard]] std::string sweep_step_verdict(const engine::SweepResult& result, std::size_t i,
                                             const RunConfig& base);

/// The conclusion that ends `format_sweep_table`: the knee and where the limit lies, or why there
/// is none, and the throughput peak; one line each. Pure.
[[nodiscard]] std::string sweep_conclusion(const engine::SweepResult& result, const RunConfig& base,
                                           Platform platform = kPlatform);

/// Writes `sweep.json` and `sweep.csv` to `base.output_dir`; throws `std::runtime_error` if it
/// cannot.
void write_sweep_files(const engine::SweepResult& result, const RunConfig& base);

}  // namespace tokstress::report
