// Record cost and shared-nothing scaling across per-worker histograms (docs/design.md 5).
#include <benchmark/benchmark.h>

#include <cstddef>
#include <random>
#include <thread>
#include <vector>

#include "tokstress/stats/histogram.hpp"

namespace {

void record_n(std::size_t n) {
    tokstress::stats::Histogram h;
    std::mt19937_64 rng(1);
    std::uniform_int_distribution<std::int64_t> dist(1, 1'000'000);
    for (std::size_t i = 0; i < n; ++i) {
        h.record(dist(rng));
    }
    auto count = h.count();
    benchmark::DoNotOptimize(count);
}

}  // namespace

static void BM_HistogramRecord(benchmark::State& state) {
    const auto n = static_cast<std::size_t>(state.range(0));
    const auto threads = static_cast<unsigned>(state.range(1));

    for ([[maybe_unused]] auto _ : state) {
        std::vector<std::thread> workers;
        workers.reserve(threads);
        for (unsigned t = 0; t < threads; ++t) {
            workers.emplace_back(record_n, n);
        }
        for (auto& w : workers) {
            w.join();
        }
    }
    state.counters["n"] = static_cast<double>(n);
    state.counters["threads"] = static_cast<double>(threads);
    state.SetItemsProcessed(state.iterations() * state.range(0) * state.range(1));
}

BENCHMARK(BM_HistogramRecord)
    ->ArgsProduct({{1 << 14, 1 << 18}, {1, 2, 4, 8}})
    ->UseRealTime()
    ->Unit(benchmark::kMicrosecond);
