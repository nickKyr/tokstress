// End-to-end self-overhead: measured TTFT vs the in-process mock's configured TTFT, next to the
// mock's own send delay, so client and mock overhead can be told apart. The overhead is reported
// twice: exactly, as the median over the requests (`*_overhead_ms_exact`, what the criterion is
// judged on), and from the summary's histogram p50 (`*_overhead_ms_p50`, in steps of 0.262 ms at a
// 500 ms TTFT; kept so results stay comparable with earlier runs). Each
// iteration runs a real (short) Engine::run(), so this benchmark is intentionally slow; it still
// reports via the n/threads convention ("threads" here is the engine's worker count) so analyze.py
// can report it alongside the micro-benchmarks.
#include <benchmark/benchmark.h>

#include <chrono>
#include <exception>

#include "exact_overhead.hpp"
#include "tokstress/engine/engine.hpp"
#include "tokstress/mock/mock_server.hpp"
#include "tokstress/report/reporter.hpp"

namespace {

using namespace std::chrono_literals;

void run_overhead(benchmark::State& state, const tokstress::mock::MockConfig& mock_cfg,
                  tokstress::Duration warmup) {
    double overhead_ms = 0.0;
    double tpot_ms = 0.0;
    double exact_ttft_ms = 0.0;
    double exact_tpot_ms = 0.0;
    double mock_ms = 0.0;
    double requests_per_s = 0.0;
    double errors = 0.0;
    for ([[maybe_unused]] auto _ : state) {
        tokstress::mock::MockServer server(mock_cfg);
        server.start();

        tokstress::RunConfig cfg;
        cfg.url = server.base_url() + "/v1";
        cfg.model = "bench-model";
        cfg.concurrency = static_cast<unsigned>(state.range(0));
        cfg.workers = static_cast<unsigned>(state.range(1));
        cfg.duration = 2s;
        cfg.warmup = warmup;
        cfg.progress = false;

        tokstress::test::RecordingReporter recorder;
        tokstress::stats::RunSummary summary;
        try {
            summary = tokstress::engine::Engine(cfg).run(recorder);
        } catch (const std::exception& e) {
            // E.g. ephemeral ports used up by the previous runs' sockets in TIME_WAIT.
            state.SkipWithError(e.what());
            break;
        }
        server.stop();

        const auto exact =
            tokstress::test::exact_overhead(recorder.records(), mock_cfg.ttft, mock_cfg.itl);
        if (!exact.ttft || !exact.tpot) {
            state.SkipWithError("no measured request had a TTFT and a TPOT");
            break;
        }
        exact_ttft_ms += tokstress::to_millis(*exact.ttft);
        exact_tpot_ms += tokstress::to_millis(*exact.tpot);
        overhead_ms += tokstress::to_millis(summary.ttft.p50 - mock_cfg.ttft);
        tpot_ms += tokstress::to_millis(summary.tpot.p50 - mock_cfg.itl);
        mock_ms += tokstress::to_millis(server.send_delay().p50);
        requests_per_s += summary.requests_per_s;
        errors += static_cast<double>(summary.error_count());
    }
    const auto runs = static_cast<double>(state.iterations());
    state.counters["n"] = static_cast<double>(state.range(0));
    state.counters["threads"] = static_cast<double>(state.range(1));
    state.counters["ttft_overhead_ms_exact"] = exact_ttft_ms / runs;
    state.counters["tpot_overhead_ms_exact"] = exact_tpot_ms / runs;
    state.counters["ttft_overhead_ms_p50"] = overhead_ms / runs;
    state.counters["tpot_overhead_ms_p50"] = tpot_ms / runs;
    state.counters["mock_send_delay_ms_p50"] = mock_ms / runs;
    state.counters["req_per_s"] = requests_per_s / runs;
    state.counters["errors"] = errors / runs;
}

}  // namespace

// The 100-stream acceptance load; larger n is a capacity trend, not a criterion.
static void BM_E2eOverhead(benchmark::State& state) {
    tokstress::mock::MockConfig mock_cfg;
    mock_cfg.ttft = 50ms;
    mock_cfg.itl = 10ms;
    mock_cfg.output_tokens = 5;
    run_overhead(state, mock_cfg, 1s);
}

// The 2,000-stream acceptance load: staggered, below 3,000 req/s.
static void BM_E2eOverheadPaced(benchmark::State& state) {
    tokstress::mock::MockConfig mock_cfg;
    mock_cfg.ttft = 500ms;
    mock_cfg.itl = 50ms;
    mock_cfg.output_tokens = 5;
    mock_cfg.ttft_jitter = 200ms;
    mock_cfg.jitter_duration = 1500ms;
    run_overhead(state, mock_cfg, 3s);
}

BENCHMARK(BM_E2eOverhead)
    ->ArgsProduct({{100, 1000, 2000}, {4, 8}})
    ->Iterations(1)
    ->UseRealTime()
    ->Unit(benchmark::kMillisecond);
BENCHMARK(BM_E2eOverheadPaced)
    ->ArgsProduct({{2000}, {4, 8}})
    ->Iterations(1)
    ->UseRealTime()
    ->Unit(benchmark::kMillisecond);
