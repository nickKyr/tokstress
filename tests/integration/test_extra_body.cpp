#include <gtest/gtest.h>

#include <chrono>
#include <nlohmann/json.hpp>
#include <string>

#include "test_helpers.hpp"
#include "tokstress/engine/engine.hpp"
#include "tokstress/report/reporter.hpp"

// --extra-body reaches the server in every request, for both API shapes (docs/design.md 2.1).

using namespace tokstress;
using namespace std::chrono_literals;

namespace {

class ExtraBodyRequests : public testing::TestWithParam<BackendKind> {};

}  // namespace

TEST_P(ExtraBodyRequests, EveryRequestCarriesItAndKeepsItsOwnFields) {
    mock::MockConfig mock_cfg;
    mock_cfg.ttft = 2ms;
    mock_cfg.itl = 1ms;
    mock_cfg.output_tokens = 2;
    mock_cfg.record_prompts = true;
    mock::MockServer server(mock_cfg);
    server.start();
    RunConfig cfg = test::config_for(server);
    cfg.backend = GetParam();
    cfg.duration = 300ms;
    cfg.extra_body = R"({"chat_template_kwargs":{"enable_thinking":false},"top_k":20})";

    report::Reporter reporter;
    const auto summary = engine::Engine(cfg).run(reporter);
    EXPECT_EQ(summary.error_count(), 0U);
    const auto received = server.received_requests();
    ASSERT_GT(received.size(), 5U);
    for (const auto& r : received) {
        const auto body = nlohmann::json::parse(r.body);
        EXPECT_EQ(body["chat_template_kwargs"]["enable_thinking"], false);
        EXPECT_EQ(body["top_k"], 20);
        EXPECT_EQ(body["model"], cfg.model);
        EXPECT_EQ(body["stream"], true);
        EXPECT_TRUE(body.contains("max_tokens"));
        EXPECT_TRUE(body.contains(GetParam() == BackendKind::OpenAiChat ? "messages" : "prompt"));
    }
}

INSTANTIATE_TEST_SUITE_P(Backends, ExtraBodyRequests,
                         testing::Values(BackendKind::OpenAiChat, BackendKind::OpenAiCompletions));

TEST(ExtraBodyEngine, RejectsAnInvalidOneBeforeTheRun) {
    RunConfig cfg;
    cfg.url = "http://127.0.0.1:1/v1";
    cfg.model = "m";
    cfg.extra_body = R"({"max_tokens": 1})";
    EXPECT_THROW(engine::Engine{cfg}, engine::StartupError);
    cfg.extra_body = "not json";
    EXPECT_THROW(engine::Engine{cfg}, engine::StartupError);
}
