#include <gtest/gtest.h>

#include "test_helpers.hpp"
#include "tokstress/engine/engine.hpp"
#include "tokstress/report/reporter.hpp"

using namespace tokstress;

// End to end: the summary must separate "hit max_tokens" from "the model stopped early", and
// report per-request token means, so a run where the model stops early is visible (the mock
// caps output at max_tokens and sends finish_reason like a real server).

namespace {

stats::RunSummary run_against(const mock::MockConfig& mock_cfg, double max_tokens,
                              BackendKind backend = BackendKind::OpenAiChat) {
    mock::MockServer server(mock_cfg);
    server.start();
    RunConfig cfg = test::config_for(server);
    cfg.backend = backend;
    cfg.output_len.mean = max_tokens;  // fixed distribution: every request asks for this cap
    cfg.duration = std::chrono::milliseconds(500);
    engine::Engine engine(cfg);
    report::Reporter null_reporter;
    return engine.run(null_reporter);
}

}  // namespace

TEST(FinishReasonIntegration, ModelStoppingEarlyIsReportedAsStop) {
    mock::MockConfig mock_cfg;
    mock_cfg.output_tokens = 6;
    const auto summary = run_against(mock_cfg, 64.0);
    ASSERT_GT(summary.succeeded, 0U);
    EXPECT_EQ(summary.finished_stop, summary.succeeded);
    EXPECT_EQ(summary.finished_length, 0U);
    EXPECT_DOUBLE_EQ(summary.mean_output_tokens, 6.0);
    ASSERT_TRUE(summary.mean_max_output_tokens.has_value());
    EXPECT_DOUBLE_EQ(*summary.mean_max_output_tokens, 64.0);
    ASSERT_TRUE(summary.mean_prompt_tokens.has_value());
    EXPECT_GT(*summary.mean_prompt_tokens, 0.0);
    EXPECT_FALSE(summary.goodput.has_value()) << "no SLO configured";
}

TEST(FinishReasonIntegration, HittingMaxTokensIsReportedAsLength) {
    mock::MockConfig mock_cfg;
    mock_cfg.output_tokens = 16;
    for (const auto backend : {BackendKind::OpenAiChat, BackendKind::OpenAiCompletions}) {
        const auto summary = run_against(mock_cfg, 4.0, backend);
        ASSERT_GT(summary.succeeded, 0U);
        EXPECT_EQ(summary.finished_length, summary.succeeded);
        EXPECT_EQ(summary.finished_stop, 0U);
        EXPECT_DOUBLE_EQ(summary.mean_output_tokens, 4.0)
            << "the final empty-text chunk must not count as a token";
    }
}

TEST(FinishReasonIntegration, InferredFromUsageWhenServerSendsNoFinishReason) {
    mock::MockConfig mock_cfg;
    mock_cfg.output_tokens = 16;
    mock_cfg.send_finish_reason = false;
    const auto summary = run_against(mock_cfg, 4.0);
    ASSERT_GT(summary.succeeded, 0U);
    EXPECT_EQ(summary.finished_length, summary.succeeded);
}

TEST(FinishReasonIntegration, UnknownWithoutFinishReasonOrUsage) {
    mock::MockConfig mock_cfg;
    mock_cfg.output_tokens = 6;
    mock_cfg.send_finish_reason = false;
    mock_cfg.include_usage = false;
    const auto summary = run_against(mock_cfg, 64.0);
    ASSERT_GT(summary.succeeded, 0U);
    EXPECT_EQ(summary.finished_unknown, summary.succeeded);
    EXPECT_FALSE(summary.mean_prompt_tokens.has_value());
    EXPECT_TRUE(summary.tokens_estimated);
}
