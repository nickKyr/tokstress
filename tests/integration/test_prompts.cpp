#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "test_helpers.hpp"
#include "tokstress/engine/engine.hpp"
#include "tokstress/report/reporter.hpp"

// What the server gets to see of the prompts: regression tests for the prompt-cache hits that made
// TTFT look far too good against a real llama.cpp server.

using namespace tokstress;
using namespace std::chrono_literals;

namespace {

/// A few tokens, at ~4 characters each.
constexpr std::size_t kFewTokens = 16;

std::size_t common_prefix(const std::string& a, const std::string& b) {
    const auto n = std::min(a.size(), b.size());
    return static_cast<std::size_t>(
        std::mismatch(a.begin(), a.begin() + static_cast<std::ptrdiff_t>(n), b.begin()).first -
        a.begin());
}

mock::MockConfig recording_mock() {
    mock::MockConfig cfg;
    cfg.ttft = 2ms;
    cfg.itl = 1ms;
    cfg.output_tokens = 2;
    cfg.record_prompts = true;
    return cfg;
}

stats::RunSummary run(const RunConfig& cfg) {
    report::Reporter reporter;
    return engine::Engine(cfg).run(reporter);
}

/// Keeps the records the engine reports.
class RecordingReporter : public report::Reporter {
public:
    void on_finish(const stats::RunSummary& /*summary*/,
                   std::span<const stats::RequestRecord> records) override {
        records_.assign(records.begin(), records.end());
    }
    [[nodiscard]] std::vector<std::uint64_t> hashes() const {
        std::vector<std::uint64_t> out;
        for (const auto& r : records_) {
            out.push_back(r.prompt_hash);
        }
        std::sort(out.begin(), out.end());
        return out;
    }

private:
    std::vector<stats::RequestRecord> records_;
};

/// The prompt hashes of a run, sorted, and its summary.
std::pair<std::vector<std::uint64_t>, stats::RunSummary> run_with_hashes(const RunConfig& cfg) {
    RecordingReporter reporter;
    auto summary = engine::Engine(cfg).run(reporter);
    return {reporter.hashes(), summary};
}

bool has_duplicates(std::vector<std::string> values) {
    std::sort(values.begin(), values.end());
    return std::adjacent_find(values.begin(), values.end()) != values.end();
}

std::size_t longest_common_prefix(const std::vector<mock::ReceivedRequest>& requests) {
    // Sorted, the most similar prompts are neighbours: this compares every pair.
    std::vector<std::string> prompts;
    for (const auto& r : requests) {
        prompts.push_back(r.prompt);
    }
    std::sort(prompts.begin(), prompts.end());
    std::size_t longest = 0;
    for (std::size_t i = 1; i < prompts.size(); ++i) {
        longest = std::max(longest, common_prefix(prompts[i - 1], prompts[i]));
    }
    return longest;
}

class PromptUniqueness : public testing::TestWithParam<BackendKind> {};

}  // namespace

TEST_P(PromptUniqueness, NonSharedPromptsHaveAtMostAFewTokensInCommon) {
    mock::MockServer server(recording_mock());
    server.start();
    RunConfig cfg = test::config_for(server);
    cfg.backend = GetParam();
    cfg.input_len.mean = 1200;
    cfg.concurrency = 4;
    EXPECT_EQ(run(cfg).error_count(), 0U);
    const auto received = server.received_requests();
    ASSERT_GT(received.size(), 10U);
    for (std::size_t i = 1; i < received.size(); ++i) {
        EXPECT_GE(received[i].prompt.size(), 4800U);
        // The completions prompt starts with the same role label every time.
        const std::size_t label = received[i].prompt.rfind("user: ", 0) == 0 ? 6 : 0;
        EXPECT_LE(common_prefix(received[i - 1].prompt, received[i].prompt), kFewTokens + label);
    }
    EXPECT_LE(longest_common_prefix(received), 2 * kFewTokens) << "not only consecutive ones";
}

INSTANTIATE_TEST_SUITE_P(Backends, PromptUniqueness,
                         testing::Values(BackendKind::OpenAiChat, BackendKind::OpenAiCompletions));

TEST(Prompts, UniqueContentFollowsASharedPrefix) {
    mock::MockServer server(recording_mock());
    server.start();
    RunConfig cfg = test::config_for(server);
    cfg.prefix_groups = 1;
    cfg.prefix_tokens = 300;
    ASSERT_EQ(run(cfg).error_count(), 0U);
    const auto received = server.received_requests();
    ASSERT_GT(received.size(), 10U);
    for (const auto& r : received) {
        EXPECT_EQ(r.system_prompt_hash, received[0].system_prompt_hash) << "also across workers";
    }
    EXPECT_LE(longest_common_prefix(received), 2 * kFewTokens);
}

TEST(Prompts, NeighbouringSeedsDoNotRepeatEachOther) {
    mock::MockServer server(recording_mock());
    server.start();
    RunConfig cfg = test::config_for(server);
    cfg.seed = 42;
    cfg.duration = 200ms;
    run(cfg);
    cfg.seed = 43;
    run(cfg);
    const auto received = server.received_requests();
    ASSERT_GT(received.size(), 10U);
    EXPECT_LE(longest_common_prefix(received), 2 * kFewTokens);
}

TEST(Prompts, LongPromptsDoNotDelayTheSend) {
    mock::MockServer server(recording_mock());
    server.start();
    RunConfig cfg = test::config_for(server);
    cfg.concurrency = 1;
    cfg.workers = 1;
    cfg.input_len.mean = cfg.input_len.max_tokens =
        50'000;  // several ms to build, in a debug build
    cfg.duration = 1s;
    EXPECT_GT(run(cfg).succeeded, 0U);
    const auto summary = run(cfg);
    EXPECT_LT(summary.schedule_delay.p50, 1ms);
}

TEST(Prompts, CachedTokensReportedByTheServerReachTheSummary) {
    auto mock_cfg = recording_mock();
    mock_cfg.cached_tokens = 12;
    mock::MockServer usage_server(mock_cfg);
    usage_server.start();
    const auto from_usage = run(test::config_for(usage_server));
    EXPECT_EQ(from_usage.cache_reported, from_usage.succeeded);
    EXPECT_DOUBLE_EQ(from_usage.mean_cached_prompt_tokens.value_or(0), 12.0);
    EXPECT_NEAR(from_usage.cached_prompt_share.value_or(0),
                12.0 / from_usage.mean_prompt_tokens.value_or(1), 1e-9);

    mock_cfg.cached_tokens.reset();
    mock_cfg.timings_cache_n = 5;
    mock::MockServer llamacpp(mock_cfg);
    llamacpp.start();
    EXPECT_DOUBLE_EQ(run(test::config_for(llamacpp)).mean_cached_prompt_tokens.value_or(0), 5.0);

    mock::MockServer silent(recording_mock());
    silent.start();
    EXPECT_FALSE(run(test::config_for(silent)).mean_cached_prompt_tokens.has_value());
}

// Regression test for the suspected cause of 97 % cached prompts against llama.cpp: it was a rerun
// with the same seed, not workers repeating each other's prompts - this pins that down.
TEST(Prompts, AMultiWorkerRunSendsNoPromptTwice) {
    for (const std::uint32_t groups : {0U, 2U}) {
        mock::MockServer server(recording_mock());
        server.start();
        RunConfig cfg = test::config_for(server);
        cfg.mode = LoadMode::Poisson;
        cfg.rate_per_s = 200;
        cfg.workers = 8;
        cfg.duration = 1s;
        cfg.prefix_groups = groups;
        cfg.prefix_tokens = 64;
        const auto [hashes, summary] = run_with_hashes(cfg);
        ASSERT_GT(hashes.size(), 50U);
        EXPECT_EQ(std::adjacent_find(hashes.begin(), hashes.end()), hashes.end())
            << "duplicate prompt_hash, groups=" << groups;

        // The server's view: the user message, i.e. the part after any shared prefix.
        std::vector<std::string> prompts;
        for (const auto& r : server.received_requests()) {
            prompts.push_back(r.prompt);
        }
        EXPECT_EQ(prompts.size(), summary.total_requests);
        EXPECT_FALSE(has_duplicates(prompts)) << "groups=" << groups;
    }
}

TEST(Prompts, TheSeedIsRandomUnlessGivenAndAGivenOneRepeatsThePrompts) {
    mock::MockServer server(recording_mock());
    server.start();
    RunConfig cfg = test::config_for(server);
    cfg.duration = 200ms;
    cfg.seed.reset();  // the CLI default: a random seed per run

    const auto [random_a, summary_a] = run_with_hashes(cfg);
    const auto [random_b, summary_b] = run_with_hashes(cfg);
    EXPECT_TRUE(summary_a.seed_random);
    EXPECT_NE(summary_a.seed, summary_b.seed);
    std::vector<std::uint64_t> common;
    std::set_intersection(random_a.begin(), random_a.end(), random_b.begin(), random_b.end(),
                          std::back_inserter(common));
    EXPECT_TRUE(common.empty()) << "two runs without --seed must not replay each other's prompts";

    cfg.seed = summary_a.seed;
    cfg.workers = 1;  // one stream: which requests a run reaches does not depend on timing
    cfg.concurrency = 1;
    const auto [given_a, given_summary] = run_with_hashes(cfg);
    const auto [given_b, unused] = run_with_hashes(cfg);
    EXPECT_FALSE(given_summary.seed_random);
    EXPECT_EQ(given_summary.seed, summary_a.seed);
    const auto n = std::min(given_a.size(), given_b.size());
    ASSERT_GT(n, 5U);
    std::vector<std::uint64_t> shared;
    std::set_intersection(given_a.begin(), given_a.end(), given_b.begin(), given_b.end(),
                          std::back_inserter(shared));
    EXPECT_GE(shared.size(), n - 1) << "the same seed sends the same prompts";
}
