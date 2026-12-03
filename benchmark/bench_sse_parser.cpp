// Benchmarks follow one convention so benchmark/analyze.py can compute speedup and efficiency:
//   - range(0) = problem size, range(1) = number of threads
//   - counters "n" and "threads" are set; UseRealTime() so wall-clock time is measured
//
// Each thread parses its own independent copy of the stream with its own SseEventAssembler -
// shared-nothing, per docs/design.md 5 ("per-thread parsers to prove shared-nothing scaling").
#include <benchmark/benchmark.h>

#include <cstddef>
#include <string>
#include <thread>
#include <vector>

#include "tokstress/sse/sse_event_assembler.hpp"

namespace {

std::string build_stream(std::size_t n_events) {
    std::string stream;
    stream.reserve(n_events * 16);
    for (std::size_t i = 0; i < n_events; ++i) {
        stream += "data: tok\n\n";
    }
    return stream;
}

void parse_once(const std::string& stream) {
    tokstress::sse::SseEventAssembler assembler;
    std::size_t count = 0;
    assembler.feed(stream, [&](const tokstress::sse::SseEvent&) { ++count; });
    benchmark::DoNotOptimize(count);
}

}  // namespace

static void BM_SseParser(benchmark::State& state) {
    const auto n = static_cast<std::size_t>(state.range(0));
    const auto threads = static_cast<unsigned>(state.range(1));
    const std::string stream = build_stream(n);

    for ([[maybe_unused]] auto _ : state) {
        std::vector<std::thread> workers;
        workers.reserve(threads);
        for (unsigned t = 0; t < threads; ++t) {
            workers.emplace_back([&stream] { parse_once(stream); });
        }
        for (auto& w : workers) {
            w.join();
        }
    }
    state.counters["n"] = static_cast<double>(n);
    state.counters["threads"] = static_cast<double>(threads);
    state.SetItemsProcessed(state.iterations() * state.range(0) * state.range(1));
}

BENCHMARK(BM_SseParser)
    ->ArgsProduct({{1 << 10, 1 << 16}, {1, 2, 4, 8}})
    ->UseRealTime()
    ->Unit(benchmark::kMicrosecond);
