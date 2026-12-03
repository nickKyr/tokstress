// simdjson On Demand vs an nlohmann baseline on a real OpenAI chat delta chunk, following the
// n/threads convention described in benchmark/README.md (docs/design.md 5).
#include <benchmark/benchmark.h>

#include <cstddef>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "tokstress/backend/openai_chat_adapter.hpp"

namespace {

constexpr std::string_view kChunk =
    R"({"id":"chatcmpl-x","object":"chat.completion.chunk","created":1,"model":"m",)"
    R"("choices":[{"index":0,"delta":{"content":"token "},"finish_reason":null}]})";

void decode_n_simdjson(std::size_t n) {
    tokstress::backend::OpenAiChatAdapter adapter;
    for (std::size_t i = 0; i < n; ++i) {
        auto ev = adapter.parse_event(kChunk);
        benchmark::DoNotOptimize(ev);
    }
}

void decode_n_nlohmann(std::size_t n) {
    for (std::size_t i = 0; i < n; ++i) {
        const auto doc = nlohmann::json::parse(kChunk);
        std::string content = doc["choices"][0]["delta"]["content"].get<std::string>();
        benchmark::DoNotOptimize(content);
    }
}

void run_threaded(benchmark::State& state, void (*decode_n)(std::size_t)) {
    const auto n = static_cast<std::size_t>(state.range(0));
    const auto threads = static_cast<unsigned>(state.range(1));
    for ([[maybe_unused]] auto _ : state) {
        std::vector<std::thread> workers;
        workers.reserve(threads);
        for (unsigned t = 0; t < threads; ++t) {
            workers.emplace_back(decode_n, n);
        }
        for (auto& w : workers) {
            w.join();
        }
    }
    state.counters["n"] = static_cast<double>(n);
    state.counters["threads"] = static_cast<double>(threads);
    state.SetItemsProcessed(state.iterations() * state.range(0) * state.range(1));
}

}  // namespace

static void BM_ChunkDecodeSimdjson(benchmark::State& state) {
    run_threaded(state, decode_n_simdjson);
}
static void BM_ChunkDecodeNlohmann(benchmark::State& state) {
    run_threaded(state, decode_n_nlohmann);
}

BENCHMARK(BM_ChunkDecodeSimdjson)
    ->ArgsProduct({{1 << 10, 1 << 14}, {1, 2, 4, 8}})
    ->UseRealTime()
    ->Unit(benchmark::kMicrosecond);
BENCHMARK(BM_ChunkDecodeNlohmann)
    ->ArgsProduct({{1 << 10, 1 << 14}, {1, 2, 4, 8}})
    ->UseRealTime()
    ->Unit(benchmark::kMicrosecond);
