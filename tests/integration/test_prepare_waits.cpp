#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <thread>

#include "test_helpers.hpp"
#include "tokstress/arrival/arrival_process.hpp"
#include "tokstress/backend/openai_chat_adapter.hpp"
#include "tokstress/engine/engine.hpp"
#include "tokstress/engine/run_control.hpp"
#include "tokstress/engine/worker.hpp"
#include "tokstress/report/reporter.hpp"

// A worker whose requests are not prepared in time waits for them on its event loop, which delays
// all its streams. That is counted and reported.

using namespace tokstress;
using namespace std::chrono_literals;

namespace {

/// Takes far longer to prepare a request than the mock takes to answer one.
class SlowWorkload final : public workload::WorkloadSource {
public:
    workload::GeneratedRequest next(std::uint64_t /*seq*/) override {
        std::this_thread::sleep_for(kDelay);
        workload::GeneratedRequest req;
        req.messages.push_back({"user", "hello"});
        req.max_output_tokens = 1;
        return req;
    }
    [[nodiscard]] bool is_deterministic() const override { return true; }

    static constexpr auto kDelay = 20ms;
};

}  // namespace

TEST(PrepareWaitsIntegration, AWorkerCountsItsWaitsWithoutTheWarmupOnes) {
    mock::MockConfig mock_cfg;
    mock_cfg.ttft = 0ms;
    mock_cfg.itl = 0ms;
    mock_cfg.output_tokens = 1;
    mock::MockServer server(mock_cfg);
    server.start();

    RunConfig cfg = test::config_for(server);
    cfg.warmup = 500ms;
    cfg.duration = 500ms;
    const backend::OpenAiChatAdapter backend;
    std::atomic<std::uint64_t> next_seq{0};
    engine::RunControl control(cfg.abort_after);
    stats::LiveCounters live;
    const net::Endpoint endpoint = net::parse_endpoint(cfg.url);
    engine::Worker worker(0, {&cfg, &backend, &next_seq, &control, nullptr},
                          std::make_unique<SlowWorkload>(), nullptr, endpoint, 0, live, 1, 0, 8,
                          nullptr);
    worker.start_preparing();
    worker.wait_prepared();
    const TimePoint t0 = tokstress::now();
    control.start(t0, t0 + cfg.warmup + cfg.duration);
    worker.run(t0);

    const auto& records = worker.recorder().records();
    const auto measured = static_cast<std::uint64_t>(
        std::count_if(records.begin(), records.end(), [](const auto& r) { return !r.warmup; }));
    const auto& waits = worker.recorder().prepare_waits();
    ASSERT_GT(measured, 2U);
    ASSERT_GT(records.size(), measured + 2) << "warm-up requests waited, too";
    // Every request but the first few has to be waited for.
    EXPECT_LE(waits.count, measured);
    EXPECT_GE(waits.count, measured / 2);
    EXPECT_GT(waits.longest, Duration(SlowWorkload::kDelay) / 4);
    EXPECT_GE(waits.total, waits.longest);
    // The last wait may outlast the run by one preparation; a busy machine makes that longer.
    EXPECT_LE(waits.total, cfg.duration + waits.longest);
}

TEST(PrepareWaitsIntegration, TheEngineReportsThem) {
    mock::MockServer server(mock::MockConfig{});
    server.start();

    // All streams start at once, but only a few prompts of this size (4 MB) fit in the 16 MiB kept
    // ready, so the others wait for theirs.
    RunConfig cfg = test::config_for(server);
    cfg.workers = 1;
    cfg.concurrency = 8;
    cfg.duration = 200ms;
    cfg.input_len.mean = 1'000'000;
    cfg.input_len.max_tokens = 1'000'000;
    report::Reporter reporter;
    const auto summary = engine::Engine(cfg).run(reporter);

    EXPECT_GE(summary.prepare_waits.count, 1U);
    EXPECT_GT(summary.prepare_waits.longest, Duration::zero());
    EXPECT_DOUBLE_EQ(summary.worst_worker_blocked_share,
                     std::chrono::duration<double>(summary.prepare_waits.total).count() /
                         std::chrono::duration<double>(cfg.duration).count())
        << "there is one worker";
}
