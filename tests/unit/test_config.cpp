#include <gtest/gtest.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

#include "tokstress/config.hpp"
#include "tokstress/engine/engine.hpp"

using namespace tokstress;

TEST(ParseDuration, PlainSecondsWhenNoUnit) {
    const auto d = parse_duration("30");
    ASSERT_TRUE(d.has_value());
    EXPECT_EQ(*d, std::chrono::seconds(30));
}

TEST(ParseDuration, Milliseconds) {
    const auto d = parse_duration("500ms");
    ASSERT_TRUE(d.has_value());
    EXPECT_EQ(*d, std::chrono::milliseconds(500));
}

TEST(ParseDuration, SecondsUnit) {
    EXPECT_EQ(*parse_duration("30s"), std::chrono::seconds(30));
}

TEST(ParseDuration, MinutesAndHours) {
    EXPECT_EQ(*parse_duration("2m"), std::chrono::minutes(2));
    EXPECT_EQ(*parse_duration("1h"), std::chrono::hours(1));
}

TEST(ParseDuration, FractionalValue) {
    EXPECT_EQ(*parse_duration("1.5s"), std::chrono::milliseconds(1500));
}

TEST(ParseDuration, WhitespaceTolerated) {
    EXPECT_EQ(*parse_duration(" 30 s "), std::chrono::seconds(30));
}

TEST(ParseDuration, RejectsEmpty) {
    EXPECT_FALSE(parse_duration("").has_value());
}
TEST(ParseDuration, RejectsNoDigits) {
    EXPECT_FALSE(parse_duration("abc").has_value());
}
TEST(ParseDuration, RejectsUnknownUnit) {
    EXPECT_FALSE(parse_duration("30x").has_value());
}
TEST(ParseDuration, RejectsNegative) {
    EXPECT_FALSE(parse_duration("-5s").has_value());
}

TEST(FormatDuration, ParseDurationReadsItBackExactly) {
    using namespace std::chrono_literals;
    EXPECT_EQ(format_duration(0s), "0s");
    EXPECT_EQ(format_duration(30s), "30s");
    EXPECT_EQ(format_duration(2min), "120s");
    EXPECT_EQ(format_duration(500ms), "500ms");
    EXPECT_EQ(format_duration(1500ms), "1500ms");
    EXPECT_EQ(format_duration(250us), "0.25ms");
    EXPECT_EQ(format_duration(1ns), "0.000001ms");
    for (const Duration d : {Duration(0s), Duration(30s), Duration(500ms), Duration(1500ms),
                             Duration(250us), Duration(12'345'678ns), Duration(600s)}) {
        EXPECT_EQ(parse_duration(format_duration(d)), d) << format_duration(d);
    }
}

TEST(RedactApiKey, EmptyKeyIsNone) {
    EXPECT_EQ(redact_api_key(""), "(none)");
}
TEST(RedactApiKey, ShortKeyFullyMasked) {
    EXPECT_EQ(redact_api_key("abcd"), "****");
}
TEST(RedactApiKey, LongKeyKeepsEnds) {
    const auto redacted = redact_api_key("sk-abcdefghijklmnop");
    EXPECT_EQ(redacted.substr(0, 2), "sk");
    EXPECT_EQ(redacted.substr(redacted.size() - 2), "op");
    EXPECT_EQ(redacted.find("abcdefg"), std::string::npos) << "secret must not appear verbatim";
}

TEST(ReadApiKeyFromEnv, PrefersTokstressSpecificVar) {
#if defined(_WIN32)
    GTEST_SKIP() << "setenv/unsetenv are POSIX-only";
#else
    setenv("TOKSTRESS_API_KEY", "tok-key", 1);
    setenv("OPENAI_API_KEY", "openai-key", 1);
    EXPECT_EQ(read_api_key_from_env(), "tok-key");
    unsetenv("TOKSTRESS_API_KEY");
    EXPECT_EQ(read_api_key_from_env(), "openai-key");
    unsetenv("OPENAI_API_KEY");
    EXPECT_EQ(read_api_key_from_env(), "");
#endif
}

namespace {

RunConfig minimal_valid_config() {
    RunConfig cfg;
    cfg.url = "http://localhost:8000/v1";
    cfg.model = "m";
    cfg.mode = LoadMode::ClosedLoop;
    cfg.concurrency = 1;
    cfg.duration = std::chrono::seconds(1);
    return cfg;
}

}  // namespace

TEST(Validate, MinimalConfigIsValid) {
    EXPECT_TRUE(validate(minimal_valid_config()).empty());
}

TEST(Validate, RejectsEmptyUrlAndModel) {
    RunConfig cfg = minimal_valid_config();
    cfg.url.clear();
    cfg.model.clear();
    const auto problems = validate(cfg);
    EXPECT_GE(problems.size(), 2U) << "both problems should be reported, not just the first";
}

TEST(Validate, RejectsBadUrlScheme) {
    RunConfig cfg = minimal_valid_config();
    cfg.url = "ftp://example.com";
    EXPECT_FALSE(validate(cfg).empty());
}

TEST(Validate, ClosedLoopRequiresPositiveConcurrency) {
    RunConfig cfg = minimal_valid_config();
    cfg.concurrency = 0;
    EXPECT_FALSE(validate(cfg).empty());
}

TEST(Validate, PoissonRequiresPositiveRate) {
    RunConfig cfg = minimal_valid_config();
    cfg.mode = LoadMode::Poisson;
    cfg.rate_per_s = 0;
    EXPECT_FALSE(validate(cfg).empty());
    cfg.rate_per_s = 10;
    EXPECT_TRUE(validate(cfg).empty());
}

TEST(Validate, RejectsNonPositiveDuration) {
    RunConfig cfg = minimal_valid_config();
    cfg.duration = std::chrono::seconds(0);
    EXPECT_FALSE(validate(cfg).empty());
}

TEST(Validate, JsonlWorkloadRequiresExistingDataset) {
    RunConfig cfg = minimal_valid_config();
    cfg.workload = WorkloadKind::JsonlReplay;
    cfg.dataset_path.clear();
    EXPECT_FALSE(validate(cfg).empty());
    cfg.dataset_path = "/no/such/file.jsonl";
    EXPECT_FALSE(validate(cfg).empty());
}

TEST(Validate, RejectsInvertedLengthBounds) {
    RunConfig cfg = minimal_valid_config();
    cfg.input_len.min_tokens = 100;
    cfg.input_len.max_tokens = 10;
    EXPECT_FALSE(validate(cfg).empty());
}

TEST(RunConfigDefaults, EveryRequestPhaseHasAFiniteLimit) {
    const RunConfig cfg;
    EXPECT_EQ(cfg.request_timeout, std::chrono::seconds(600));
    EXPECT_EQ(cfg.ttft_timeout, std::chrono::seconds(30));
    EXPECT_EQ(cfg.first_byte_timeout, std::chrono::seconds(30));
    EXPECT_EQ(cfg.connect_timeout, std::chrono::seconds(10));
    EXPECT_EQ(cfg.drain_timeout, std::chrono::seconds(30));
    EXPECT_FALSE(cfg.connect_concurrency.has_value());
    EXPECT_FALSE(cfg.seed.has_value()) << "random per run unless --seed is given";
}

TEST(ResolveSeed, DrawsAnUnsetSeedAndKeepsAGivenOne) {
    RunConfig given;
    given.seed = 42;
    resolve_seed(given);
    EXPECT_EQ(given.seed, 42U);
    EXPECT_FALSE(given.seed_random);

    RunConfig a;
    RunConfig b;
    resolve_seed(a);
    resolve_seed(b);
    ASSERT_TRUE(a.seed && b.seed);
    EXPECT_TRUE(a.seed_random);
    EXPECT_NE(*a.seed, *b.seed) << "1 in 2^64 to fail";
    const auto first = a.seed;
    resolve_seed(a);
    EXPECT_EQ(a.seed, first) << "resolving twice (CLI, then engine) keeps the seed";
    EXPECT_TRUE(a.seed_random);
}

TEST(ValidateConfig, RejectsZeroConnectConcurrency) {
    RunConfig cfg;
    cfg.url = "http://localhost/v1";
    cfg.model = "m";
    EXPECT_TRUE(validate(cfg).empty());
    cfg.connect_concurrency = 0U;
    EXPECT_FALSE(validate(cfg).empty());
}

TEST(ConnectConcurrency, DefaultsToAtLeastTheWorkersAndWarnsOnlyIfSet) {
    using engine::connect_concurrency_warning;
    using engine::resolve_connect_concurrency;
    EXPECT_EQ(resolve_connect_concurrency(std::nullopt, 4), 8U);
    EXPECT_EQ(resolve_connect_concurrency(std::nullopt, 16), 16U);
    EXPECT_EQ(resolve_connect_concurrency(3U, 16), 3U);
    EXPECT_FALSE(connect_concurrency_warning(std::nullopt, 16).has_value());
    EXPECT_FALSE(connect_concurrency_warning(16U, 16).has_value());
    const auto warning = connect_concurrency_warning(8U, 16);
    ASSERT_TRUE(warning.has_value()) << "also if it is set to the usual default";
    EXPECT_NE(warning->find("--connect-concurrency 8"), std::string::npos);
}

TEST(RequestTimeoutWarning, ComparesTheLongestOutputAtTenTokensPerSecond) {
    using engine::request_timeout_warning;
    EXPECT_FALSE(request_timeout_warning(6000, std::chrono::seconds(600)).has_value());
    const auto warning = request_timeout_warning(6001, std::chrono::seconds(600));
    ASSERT_TRUE(warning.has_value());
    EXPECT_NE(warning->find("6001 tokens"), std::string::npos) << *warning;
    EXPECT_FALSE(request_timeout_warning(1'000'000, Duration::zero()).has_value()) << "no limit";
    EXPECT_FALSE(request_timeout_warning(0, std::chrono::seconds(1)).has_value());
}

TEST(LongestOutput, DependsOnTheDistributionOrTheDataset) {
    using engine::longest_output;
    RunConfig cfg;
    cfg.output_len.mean = 200;
    cfg.output_len.spread = 50;
    cfg.output_len.max_tokens = 8000;
    EXPECT_EQ(longest_output(cfg, nullptr), 200U) << "fixed";
    cfg.output_len.kind = LengthDistKind::Uniform;
    EXPECT_EQ(longest_output(cfg, nullptr), 250U);
    cfg.output_len.kind = LengthDistKind::Normal;
    EXPECT_EQ(longest_output(cfg, nullptr), 8000U);
    cfg.output_len.max_tokens = 100;
    cfg.output_len.kind = LengthDistKind::Fixed;
    EXPECT_EQ(longest_output(cfg, nullptr), 100U) << "capped";
    std::vector<workload::GeneratedRequest> rows(2);
    rows[0].max_output_tokens = 9000;
    rows[1].max_output_tokens = 10;
    EXPECT_EQ(longest_output(cfg, &rows), 9000U);
}

TEST(DeadlineAfter, ZeroAndHugeTimeoutsNeverPassOrOverflow) {
    const TimePoint t = now();
    EXPECT_EQ(deadline_after(t, std::chrono::seconds(5)), t + std::chrono::seconds(5));
    EXPECT_EQ(deadline_after(t, Duration::zero()), t + kNoLimit);
    EXPECT_EQ(deadline_after(t, Duration::max()), t + kNoLimit);
    EXPECT_GT(deadline_after(deadline_after(t, Duration::zero()) - kNoLimit, Duration::zero()), t);
}

TEST(ExtraBody, AcceptsObjectsWithNewFieldsOnly) {
    EXPECT_FALSE(extra_body_error(R"({"chat_template_kwargs":{"enable_thinking":false}})"));
    EXPECT_FALSE(extra_body_error("{}"));
    EXPECT_FALSE(extra_body_error(R"({"options":{"model":"x","stream":1}})"))
        << "only top-level fields are tokstress's";
}

TEST(ExtraBody, RejectsInvalidJsonNonObjectsAndOwnFields) {
    const auto broken = extra_body_error(R"({"a":)");
    ASSERT_TRUE(broken);
    EXPECT_NE(broken->find("not valid JSON (parse error at line 1, column"), std::string::npos)
        << *broken;
    EXPECT_TRUE(extra_body_error(""));
    for (const char* other : {"[1]", "\"text\"", "3", "null", "true"}) {
        const auto error = extra_body_error(other);
        ASSERT_TRUE(error) << other;
        EXPECT_NE(error->find("must be a JSON object"), std::string::npos) << *error;
    }
    for (const char* field :
         {"model", "messages", "prompt", "stream", "stream_options", "max_tokens"}) {
        const auto error = extra_body_error(std::string(R"({")") + field + R"(":1})");
        ASSERT_TRUE(error) << field;
        EXPECT_NE(error->find(std::string("sets ") + field + ", which tokstress sets itself"),
                  std::string::npos)
            << *error;
    }
    const auto both = extra_body_error(R"({"stream":false,"max_tokens":5,"top_k":3})");
    ASSERT_TRUE(both);
    EXPECT_NE(both->find("sets stream, max_tokens,"), std::string::npos) << *both;
}

TEST(ExtraBody, MembersAreCompactWithoutBraces) {
    EXPECT_EQ(extra_body_members(R"( { "a" : 1 , "b" : { "c" : [ true , null ] } } )"),
              R"("a":1,"b":{"c":[true,null]})");
    EXPECT_EQ(extra_body_members("{}"), "");
    EXPECT_EQ(extra_body_members(R"({"a":1,"a":2})"), R"("a":2)") << "the last duplicate wins";
}

TEST(ExtraBody, ValidateReportsIt) {
    RunConfig cfg = minimal_valid_config();
    EXPECT_TRUE(validate(cfg).empty());
    cfg.extra_body = R"({"stream":false})";
    const auto problems = validate(cfg);
    ASSERT_EQ(problems.size(), 1U);
    EXPECT_EQ(problems[0].rfind("--extra-body: sets stream", 0), 0U) << problems[0];
}
