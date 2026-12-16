#include <gtest/gtest.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <thread>

#include "test_helpers.hpp"
#include "tokstress/arrival/arrival_process.hpp"
#include "tokstress/backend/openai_chat_adapter.hpp"
#include "tokstress/engine/engine.hpp"
#include "tokstress/engine/request_preparer.hpp"
#include "tokstress/engine/run_control.hpp"
#include "tokstress/engine/worker.hpp"
#include "tokstress/report/json_summary_reporter.hpp"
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

/// Its first four requests are so large that together they fill the preparer's buffer
/// (`kMaxBufferedBytes`), and are ready at once; every later one takes `kDelay`. So when the eight
/// closed-loop slots start together, slots 5-8 find nothing ready and wait in pop(): starting
/// eight slots takes far less than `kDelay`, on any machine, sanitizers included.
class BigThenSlowWorkload final : public workload::WorkloadSource {
public:
    workload::GeneratedRequest next(std::uint64_t seq) override {
        workload::GeneratedRequest req;
        req.max_output_tokens = 1;
        if (seq < kBig) {
            req.messages.push_back(
                {"user", std::string(engine::RequestPreparer::kMaxBufferedBytes / kBig, 'x')});
            return req;
        }
        std::this_thread::sleep_for(kDelay);
        req.messages.push_back({"user", "hello"});
        return req;
    }
    [[nodiscard]] bool is_deterministic() const override { return true; }

    static constexpr std::uint64_t kBig = 4;
    static constexpr auto kDelay = 200ms;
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

    RunConfig cfg = test::config_for(server);
    cfg.workers = 1;
    cfg.concurrency = 8;
    cfg.duration = 2s;
    cfg.output_dir = (std::filesystem::temp_directory_path() /
                      ("tokstress_prepare_waits_" + std::to_string(::getpid())))
                         .string();
    report::JsonSummaryReporter reporter;
    const auto summary = engine::Engine(cfg, [](unsigned /*worker*/) {
                             return std::make_unique<BigThenSlowWorkload>();
                         }).run(reporter);

    // Slots 5-8 each waited for a request prepared after the run started; and more after them.
    EXPECT_GE(summary.prepare_waits.count, 4U);
    EXPECT_GT(summary.prepare_waits.longest, Duration(BigThenSlowWorkload::kDelay) / 2);
    EXPECT_GE(summary.prepare_waits.total, summary.prepare_waits.longest);
    EXPECT_DOUBLE_EQ(summary.worst_worker_blocked_share,
                     std::chrono::duration<double>(summary.prepare_waits.total).count() /
                         std::chrono::duration<double>(summary.window).count())
        << "there is one worker";

    // And summary.json says the same.
    std::ifstream file(std::filesystem::path(cfg.output_dir) / "summary.json");
    ASSERT_TRUE(file.is_open());
    const auto json = nlohmann::json::parse(file);
    const auto& waits = json.at("prepare_waits");
    EXPECT_EQ(waits.at("count").get<std::uint64_t>(), summary.prepare_waits.count);
    EXPECT_DOUBLE_EQ(waits.at("longest_ms").get<double>(),
                     tokstress::to_millis(summary.prepare_waits.longest));
    EXPECT_DOUBLE_EQ(waits.at("worst_worker_blocked_share").get<double>(),
                     summary.worst_worker_blocked_share);
    std::filesystem::remove_all(cfg.output_dir);
}
