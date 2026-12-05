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

namespace {

/// Writes `content` to a fresh temp file and returns its path; the file is left for the OS to
/// clean up (tests run in a throwaway CI/sandbox filesystem).
std::string write_temp_file(const std::string& content, const char* suffix) {
    const std::string path = std::string(std::getenv("TMPDIR") ? std::getenv("TMPDIR") : "/tmp") +
                             "/tokstress_test_" + std::to_string(::getpid()) + suffix;
    std::ofstream file(path);
    file << content;
    return path;
}

}  // namespace

TEST(LoadYamlConfig, OverlaysOnlyPresentKeys) {
    const std::string path = write_temp_file("model: from-yaml\nconcurrency: 7\n", ".yaml");
    RunConfig cfg;
    cfg.url = "http://default:1/v1";  // must survive, since the YAML doesn't mention url
    const auto err = load_yaml_config(path, cfg);
    ASSERT_FALSE(err.has_value()) << err.value_or("");
    EXPECT_EQ(cfg.model, "from-yaml");
    EXPECT_EQ(cfg.concurrency, 7U);
    EXPECT_EQ(cfg.url, "http://default:1/v1");
    std::remove(path.c_str());
}

TEST(LoadYamlConfig, RejectsApiKeyField) {
    const std::string path = write_temp_file("api_key: should-not-be-here\n", ".yaml");
    RunConfig cfg;
    const auto err = load_yaml_config(path, cfg);
    EXPECT_TRUE(err.has_value());
    std::remove(path.c_str());
}

TEST(LoadYamlConfig, RejectsUnknownKey) {
    const std::string path = write_temp_file("not_a_real_key: 1\n", ".yaml");
    RunConfig cfg;
    const auto err = load_yaml_config(path, cfg);
    EXPECT_TRUE(err.has_value());
    std::remove(path.c_str());
}

TEST(LoadYamlConfig, ParsesSlo) {
    const std::string path = write_temp_file("slo:\n  ttft: 500ms\n  tpot: 50ms\n", ".yaml");
    RunConfig cfg;
    const auto err = load_yaml_config(path, cfg);
    ASSERT_FALSE(err.has_value()) << err.value_or("");
    ASSERT_TRUE(cfg.slo.ttft.has_value());
    EXPECT_EQ(*cfg.slo.ttft, std::chrono::milliseconds(500));
    ASSERT_TRUE(cfg.slo.tpot.has_value());
    EXPECT_EQ(*cfg.slo.tpot, std::chrono::milliseconds(50));
    EXPECT_FALSE(cfg.slo.e2e.has_value());
    std::remove(path.c_str());
}

TEST(LoadYamlConfig, MissingFileIsAnError) {
    RunConfig cfg;
    const auto err = load_yaml_config("/no/such/config.yaml", cfg);
    EXPECT_TRUE(err.has_value());
}

TEST(LoadYamlConfig, ParsesEveryRemainingField) {
    const std::string path = write_temp_file(
        "backend: openai_completions\n"
        "mode: poisson\n"
        "rate: 7.5\n"
        "duration: 45s\n"
        "warmup: 2s\n"
        "drain_timeout: 10s\n"
        "connect_timeout: 3s\n"
        "first_byte_timeout: 15s\n"
        "ttft_timeout: 20s\n"
        "request_timeout: 90s\n"
        "workers: 6\n"
        "seed: 123\n"
        "prewarm_connections: false\n"
        "abort_after: 25s\n"
        "precise_timers: true\n"
        "max_connections: 12\n"
        "connect_concurrency: 24\n"
        "max_idle: 7s\n"
        "pin_threads: true\n"
        "workload: jsonl\n"
        "dataset: /tmp/does-not-need-to-exist.jsonl\n"
        "input_tokens:\n"
        "  mode: uniform\n"
        "  mean: 64\n"
        "  spread: 8\n"
        "  min: 10\n"
        "  max: 200\n"
        "output_tokens:\n"
        "  mode: normal\n"
        "  mean: 32\n"
        "  spread: 4\n"
        "prefix_groups: 3\n"
        "prefix_tokens: 100\n"
        "slo:\n"
        "  e2e: 1s\n"
        "tokens_from: usage_strict\n"
        "output_dir: /tmp/out\n"
        "progress: false\n",
        ".yaml");
    RunConfig cfg;
    const auto err = load_yaml_config(path, cfg);
    ASSERT_FALSE(err.has_value()) << err.value_or("");

    EXPECT_EQ(cfg.backend, BackendKind::OpenAiCompletions);
    EXPECT_EQ(cfg.mode, LoadMode::Poisson);
    EXPECT_DOUBLE_EQ(cfg.rate_per_s, 7.5);
    EXPECT_EQ(cfg.duration, std::chrono::seconds(45));
    EXPECT_EQ(cfg.warmup, std::chrono::seconds(2));
    EXPECT_EQ(cfg.drain_timeout, std::chrono::seconds(10));
    EXPECT_EQ(cfg.connect_timeout, std::chrono::seconds(3));
    EXPECT_EQ(cfg.first_byte_timeout, std::chrono::seconds(15));
    EXPECT_EQ(cfg.ttft_timeout, std::chrono::seconds(20));
    EXPECT_EQ(cfg.request_timeout, std::chrono::seconds(90));
    EXPECT_EQ(cfg.workers, 6U);
    EXPECT_EQ(cfg.seed, 123U);
    EXPECT_FALSE(cfg.prewarm_connections);
    EXPECT_EQ(cfg.abort_after, std::chrono::seconds(25));
    EXPECT_EQ(RunConfig{}.abort_after, std::chrono::seconds(10));
    EXPECT_TRUE(cfg.precise_timers);
    EXPECT_EQ(cfg.max_connections, 12U);
    EXPECT_EQ(cfg.connect_concurrency, 24U);
    EXPECT_EQ(cfg.max_idle, std::chrono::seconds(7));
    EXPECT_EQ(RunConfig{}.max_idle, std::chrono::seconds(3));
    EXPECT_TRUE(cfg.pin_threads);
    EXPECT_FALSE(RunConfig{}.precise_timers) << "opt-in";
    EXPECT_EQ(cfg.workload, WorkloadKind::JsonlReplay);
    EXPECT_EQ(cfg.dataset_path, "/tmp/does-not-need-to-exist.jsonl");
    EXPECT_EQ(cfg.input_len.kind, LengthDistKind::Uniform);
    EXPECT_DOUBLE_EQ(cfg.input_len.mean, 64.0);
    EXPECT_DOUBLE_EQ(cfg.input_len.spread, 8.0);
    EXPECT_EQ(cfg.input_len.min_tokens, 10U);
    EXPECT_EQ(cfg.input_len.max_tokens, 200U);
    EXPECT_EQ(cfg.output_len.kind, LengthDistKind::Normal);
    EXPECT_DOUBLE_EQ(cfg.output_len.mean, 32.0);
    EXPECT_EQ(cfg.prefix_groups, 3U);
    EXPECT_EQ(cfg.prefix_tokens, 100U);
    ASSERT_TRUE(cfg.slo.e2e.has_value());
    EXPECT_EQ(*cfg.slo.e2e, std::chrono::seconds(1));
    EXPECT_EQ(cfg.tokens_from, TokensFrom::UsageStrict);
    EXPECT_EQ(cfg.output_dir, "/tmp/out");
    EXPECT_FALSE(cfg.progress);

    std::remove(path.c_str());
}

TEST(LoadYamlConfig, RejectsUnknownBackendModeWorkloadOrTokensFrom) {
    for (const auto& [key, bad_value] :
         std::vector<std::pair<std::string, std::string>>{{"backend", "not_a_backend"},
                                                          {"mode", "not_a_mode"},
                                                          {"workload", "not_a_workload"},
                                                          {"tokens_from", "not_a_tokens_from"}}) {
        const std::string path = write_temp_file(key + ": " + bad_value + "\n", ".yaml");
        RunConfig cfg;
        const auto err = load_yaml_config(path, cfg);
        EXPECT_TRUE(err.has_value()) << "expected an error for " << key << ": " << bad_value;
        std::remove(path.c_str());
    }
}

TEST(LoadYamlConfig, RejectsInvalidDurationFields) {
    for (const std::string key :
         {"duration", "warmup", "drain_timeout", "connect_timeout", "abort_after",
          "first_byte_timeout", "ttft_timeout", "request_timeout"}) {
        const std::string path = write_temp_file(key + ": not-a-duration\n", ".yaml");
        RunConfig cfg;
        const auto err = load_yaml_config(path, cfg);
        EXPECT_TRUE(err.has_value()) << "expected an error for " << key;
        std::remove(path.c_str());
    }
}

TEST(LoadYamlConfig, RejectsInvalidSloDurations) {
    for (const std::string key : {"ttft", "tpot", "e2e"}) {
        const std::string path = write_temp_file("slo:\n  " + key + ": not-a-duration\n", ".yaml");
        RunConfig cfg;
        const auto err = load_yaml_config(path, cfg);
        EXPECT_TRUE(err.has_value()) << "expected an error for slo." << key;
        std::remove(path.c_str());
    }
}

TEST(LoadYamlConfig, RejectsInvalidLengthDistMode) {
    const std::string path = write_temp_file("input_tokens:\n  mode: not_a_shape\n", ".yaml");
    RunConfig cfg;
    const auto err = load_yaml_config(path, cfg);
    EXPECT_TRUE(err.has_value());
    std::remove(path.c_str());
}

TEST(LoadYamlConfig, RejectsNonMappingTopLevel) {
    const std::string path = write_temp_file("- just\n- a\n- list\n", ".yaml");
    RunConfig cfg;
    const auto err = load_yaml_config(path, cfg);
    EXPECT_TRUE(err.has_value());
    std::remove(path.c_str());
}

TEST(LoadYamlConfig, RejectsMalformedYaml) {
    const std::string path = write_temp_file("key: [unterminated\n", ".yaml");
    RunConfig cfg;
    const auto err = load_yaml_config(path, cfg);
    EXPECT_TRUE(err.has_value());
    std::remove(path.c_str());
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
    EXPECT_EQ(problems[0].rfind("extra_body: sets stream", 0), 0U) << problems[0];
}

TEST(ExtraBody, YamlTakesAJsonStringOrAMapping) {
    const auto load = [](const std::string& yaml) {
        const std::string path = std::filesystem::temp_directory_path() /
                                 ("tokstress_extra_body_" + std::to_string(::getpid()) + ".yaml");
        std::ofstream(path) << yaml;
        RunConfig cfg;
        const auto error = load_yaml_config(path, cfg);
        std::remove(path.c_str());
        EXPECT_FALSE(error) << error.value_or("");
        return cfg.extra_body;
    };
    EXPECT_EQ(load("extra_body: '{\"chat_template_kwargs\": {\"enable_thinking\": false}}'\n"),
              R"({"chat_template_kwargs": {"enable_thinking": false}})");
    EXPECT_EQ(load("extra_body: {\"chat_template_kwargs\": {\"enable_thinking\": false}}\n"),
              R"({"chat_template_kwargs":{"enable_thinking":false}})");
    EXPECT_EQ(
        load("extra_body:\n"
             "  top_k: 20\n"
             "  min_p: 0.5\n"
             "  stop: [\"END\", '7']\n"
             "  grammar: ~\n"
             "  quoted: \"false\"\n"
             "  flag: true\n"),
        R"({"flag":true,"grammar":null,"min_p":0.5,"quoted":"false","stop":["END","7"],"top_k":20})")
        << "quoted scalars stay strings";
}
