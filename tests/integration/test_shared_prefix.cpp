#include <gtest/gtest.h>

#include <map>
#include <set>

#include "test_helpers.hpp"
#include "tokstress/engine/engine.hpp"
#include "tokstress/report/reporter.hpp"

using namespace tokstress;

// Acceptance criterion: "shared-prefix workload sends identical system prompts within a group
// (verified by the mock)." The mock hashes the first "system" message of every request it
// receives; the test groups by that hash rather than trusting any client-reported group id, so
// it is verifying what actually went over the wire.
TEST(SharedPrefixIntegration, SystemPromptHashIsConstantWithinGroupAndDiffersAcrossGroups) {
    mock::MockConfig mock_cfg;
    mock_cfg.ttft = std::chrono::milliseconds(2);
    mock_cfg.output_tokens = 2;
    mock::MockServer server(mock_cfg);
    server.start();

    RunConfig cfg = test::config_for(server);
    cfg.prefix_groups = 4;
    cfg.prefix_tokens = 64;
    cfg.concurrency = 8;
    cfg.duration = std::chrono::milliseconds(500);

    engine::Engine engine(cfg);
    report::Reporter null_reporter;
    const auto summary = engine.run(null_reporter);
    ASSERT_GT(summary.total_requests, 0U);

    const auto received = server.received_requests();
    ASSERT_FALSE(received.empty());

    std::set<std::size_t> distinct_hashes;
    for (const auto& r : received) {
        ASSERT_TRUE(r.has_system_prompt) << "every request in a shared-prefix run must carry a "
                                            "system prompt";
        distinct_hashes.insert(r.system_prompt_hash);
    }
    EXPECT_EQ(distinct_hashes.size(), 4U)
        << "exactly as many distinct system-prompt hashes as configured groups";
}

TEST(SharedPrefixIntegration, DisabledByDefaultMeansNoSystemPrompt) {
    mock::MockConfig mock_cfg;
    mock_cfg.output_tokens = 2;
    mock::MockServer server(mock_cfg);
    server.start();

    RunConfig cfg = test::config_for(server);
    cfg.duration = std::chrono::milliseconds(300);
    ASSERT_EQ(cfg.prefix_groups, 0U);

    engine::Engine engine(cfg);
    report::Reporter null_reporter;
    const auto summary = engine.run(null_reporter);
    EXPECT_GT(summary.total_requests, 0U);

    for (const auto& r : server.received_requests()) {
        EXPECT_FALSE(r.has_system_prompt);
    }
}
