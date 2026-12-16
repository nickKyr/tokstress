#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "test_helpers.hpp"
#include "tokstress/engine/engine.hpp"
#include "tokstress/engine/prompt_memory.hpp"
#include "tokstress/report/reporter.hpp"

using namespace tokstress;
using namespace std::chrono_literals;

// The run-time guard on the prompts of the requests in flight, with the limit set directly: open
// loop against a server that falls behind is aborted, and requests that end give their bytes back.

namespace {

/// Requests of 1,000-token prompts (about 10 KB each in flight), `rate` per second.
RunConfig open_loop_run(const mock::MockServer& server, double rate) {
    RunConfig cfg = test::config_for(server);
    cfg.mode = LoadMode::ConstantRate;
    cfg.rate_per_s = rate;
    cfg.input_len.mean = 1000;
    cfg.input_len.max_tokens = 1000;
    cfg.duration = 2s;
    return cfg;
}

/// The limit `main` would set on a machine with `physical` bytes, for a run that holds nothing
/// else: half of it.
engine::PromptLimit limit_for(const RunConfig& cfg, std::uint64_t physical) {
    return engine::make_prompt_limit(cfg, engine::PromptMemory{}, physical);
}

stats::RunSummary run(const RunConfig& cfg, engine::PromptLimit limit) {
    engine::Engine engine(cfg);
    engine.set_prompt_limit(std::move(limit));
    report::Reporter reporter;
    return engine.run(reporter);
}

}  // namespace

TEST(PromptLimit, AnOpenLoopRunAgainstAServerThatFellBehindIsAbortedWithPartialResults) {
    mock::MockConfig slow;
    slow.ttft = 10s;  // nothing ends during the run
    mock::MockServer server(slow);
    server.start();
    RunConfig cfg = open_loop_run(server, 100);
    cfg.duration = 10s;
    cfg.drain_timeout = 1s;

    const auto started = tokstress::now();
    // 20 requests of about 10 KB: the limit is reached after about 0.2 s.
    const auto summary = run(cfg, limit_for(cfg, 2 * 200'000));
    const auto elapsed = tokstress::now() - started;

    ASSERT_TRUE(summary.abort_reason.has_value());
    EXPECT_NE(summary.abort_reason->find("requests in flight held"), std::string::npos)
        << *summary.abort_reason;
    EXPECT_NE(summary.abort_reason->find("the server fell behind --rate 100;"), std::string::npos)
        << *summary.abort_reason;
    EXPECT_LT(elapsed, 5s) << "aborted, not run to the end";
    EXPECT_LT(summary.window, 5s) << "the window ends at the abort";
    EXPECT_GT(summary.total_requests, 0U) << "the partial results are kept";
    server.stop();
}

TEST(PromptLimit, RequestsThatEndGiveTheirBytesBack) {
    mock::MockConfig fast;
    fast.ttft = 2ms;
    fast.itl = 1ms;
    fast.output_tokens = 2;
    mock::MockServer server(fast);
    server.start();
    RunConfig cfg = open_loop_run(server, 100);
    cfg.duration = 3s;

    // Room for 100 requests at once: the server may fall a whole second behind (as a slow
    // sanitizer build on a busy runner does) and the limit still holds. Without the bytes given
    // back, it would trip at the 100th of the 300 requests sent.
    constexpr std::uint64_t kRoomFor = 100;
    const std::uint64_t per_request = 2 * engine::longest_body_bytes(cfg);
    const auto summary = run(cfg, limit_for(cfg, 2 * kRoomFor * per_request));

    EXPECT_FALSE(summary.abort_reason.has_value()) << summary.abort_reason.value_or("");
    EXPECT_GE(summary.total_requests, 2 * kRoomFor)
        << "open loop sends on schedule however slow the server is: far more than the room";
    server.stop();
}

TEST(PromptLimit, NoLimitMeansNoAbort) {
    mock::MockConfig slow;
    slow.ttft = 10s;
    mock::MockServer server(slow);
    server.start();
    RunConfig cfg = open_loop_run(server, 100);
    cfg.duration = 1s;
    cfg.drain_timeout = 100ms;

    const auto summary = run(cfg, engine::PromptLimit{});

    EXPECT_FALSE(summary.abort_reason.has_value()) << summary.abort_reason.value_or("");
    server.stop();
}

TEST(PromptLimit, ADatasetGivenToTheEngineIsNotLoadedAgain) {
    mock::MockConfig fast;
    fast.ttft = 2ms;
    fast.itl = 1ms;
    fast.output_tokens = 2;
    mock::MockServer server(fast);
    server.start();
    RunConfig cfg = test::config_for(server);
    cfg.workload = WorkloadKind::JsonlReplay;
    cfg.dataset_path = "/nonexistent/never-read.jsonl";
    auto rows = std::make_shared<std::vector<workload::GeneratedRequest>>(1);
    rows->front().messages.push_back({"user", "hello"});

    engine::Engine engine(cfg);
    engine.set_dataset(rows);
    report::Reporter reporter;
    const auto summary = engine.run(reporter);

    EXPECT_GT(summary.succeeded, 0U);
    server.stop();
}
