// End-to-end self-overhead: client-added TTFT vs the in-process mock's configured TTFT, at
// increasing concurrency - the number the accuracy acceptance criteria depend on
// (docs/design.md 5). Each iteration runs a real (short) Engine::run(), so this benchmark is
// intentionally slow; it still reports via the n/threads convention ("threads" here is the
// engine's worker count) so analyze.py can plot it alongside the micro-benchmarks.
#include <benchmark/benchmark.h>

#include <chrono>

#include "tokstress/engine/engine.hpp"
#include "tokstress/mock/mock_server.hpp"
#include "tokstress/report/reporter.hpp"

namespace {

constexpr auto kConfiguredTtft = std::chrono::milliseconds(20);

}  // namespace

static void BM_E2eOverhead(benchmark::State& state) {
    const auto streams = static_cast<unsigned>(state.range(0));
    const auto workers = static_cast<unsigned>(state.range(1));

    tokstress::mock::MockConfig mock_cfg;
    mock_cfg.ttft = kConfiguredTtft;
    mock_cfg.itl = std::chrono::milliseconds(5);
    mock_cfg.output_tokens = 4;

    double overhead_ms_total = 0.0;
    for ([[maybe_unused]] auto _ : state) {
        tokstress::mock::MockServer server(mock_cfg);
        server.start();

        tokstress::RunConfig cfg;
        cfg.url = server.base_url() + "/v1";
        cfg.model = "bench-model";
        cfg.concurrency = streams;
        cfg.workers = workers;
        cfg.duration = std::chrono::seconds(2);
        cfg.warmup = std::chrono::milliseconds(300);
        cfg.progress = false;

        tokstress::engine::Engine engine(cfg);
        tokstress::report::Reporter null_reporter;
        const auto summary = engine.run(null_reporter);
        server.stop();

        overhead_ms_total +=
            tokstress::to_millis(summary.ttft.p50) - tokstress::to_millis(kConfiguredTtft);
    }

    state.counters["n"] = static_cast<double>(streams);
    state.counters["threads"] = static_cast<double>(workers);
    state.counters["ttft_overhead_ms_p50"] =
        overhead_ms_total / static_cast<double>(state.iterations());
}

BENCHMARK(BM_E2eOverhead)
    ->ArgsProduct({{100, 1000}, {4, 8}})
    ->Iterations(1)
    ->Unit(benchmark::kMillisecond);
