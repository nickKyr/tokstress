// What the prompt limit costs a request: one add_prompt() at its start and one remove_prompt() at
// its end, on counters shared by all workers. Every thread does n start/end pairs on the same
// RunControl, so the time at 8 threads is the worst contention: real workers do far fewer pairs,
// between network waits. "Off" is a run without a limit (closed loop), for comparison.
#include <benchmark/benchmark.h>

#include <cstddef>
#include <cstdint>
#include <thread>
#include <vector>

#include "tokstress/engine/run_control.hpp"
#include "tokstress/time.hpp"

namespace {

using tokstress::engine::PromptLimit;
using tokstress::engine::RunControl;

void start_and_end_n(RunControl& control, std::size_t n) {
    const tokstress::TimePoint now = tokstress::now();
    for (std::size_t i = 0; i < n; ++i) {
        control.add_prompt(10'000, now);
        control.remove_prompt(10'000);
    }
    benchmark::DoNotOptimize(control.prompt_bytes_in_flight());
}

void run_pairs(benchmark::State& state, std::uint64_t limit_bytes) {
    const auto n = static_cast<std::size_t>(state.range(0));
    const auto threads = static_cast<unsigned>(state.range(1));
    PromptLimit limit;
    limit.bytes = limit_bytes;
    RunControl control(tokstress::Duration::zero(), limit);
    control.start(tokstress::now(), tokstress::TimePoint::max());

    for ([[maybe_unused]] auto _ : state) {
        std::vector<std::thread> workers;
        workers.reserve(threads);
        for (unsigned t = 0; t < threads; ++t) {
            workers.emplace_back([&control, n] { start_and_end_n(control, n); });
        }
        for (auto& w : workers) {
            w.join();
        }
    }
    if (control.aborted()) {
        state.SkipWithError("the limit tripped");
    }
    state.counters["n"] = static_cast<double>(n);
    state.counters["threads"] = static_cast<double>(threads);
    state.SetItemsProcessed(state.iterations() * state.range(0) * state.range(1));
}

}  // namespace

static void BM_PromptLimitOn(benchmark::State& state) {
    run_pairs(state, std::uint64_t{1} << 40U);
}

static void BM_PromptLimitOff(benchmark::State& state) {
    run_pairs(state, 0);
}

BENCHMARK(BM_PromptLimitOn)
    ->ArgsProduct({{1 << 16}, {1, 2, 4, 8}})
    ->UseRealTime()
    ->Unit(benchmark::kMicrosecond);
BENCHMARK(BM_PromptLimitOff)
    ->ArgsProduct({{1 << 16}, {1, 2, 4, 8}})
    ->UseRealTime()
    ->Unit(benchmark::kMicrosecond);
