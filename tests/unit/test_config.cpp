#include <gtest/gtest.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

#include "tokstress/config.hpp"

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
        "max_consecutive_errors: 25\n"
        "precise_timers: true\n"
        "max_connections: 12\n"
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
    EXPECT_EQ(cfg.max_consecutive_errors, 25U);
    EXPECT_TRUE(cfg.precise_timers);
    EXPECT_EQ(cfg.max_connections, 12U);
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
    for (const std::string& key : {"duration", "warmup", "drain_timeout", "connect_timeout",
                                   "first_byte_timeout", "ttft_timeout", "request_timeout"}) {
        const std::string path = write_temp_file(key + ": not-a-duration\n", ".yaml");
        RunConfig cfg;
        const auto err = load_yaml_config(path, cfg);
        EXPECT_TRUE(err.has_value()) << "expected an error for " << key;
        std::remove(path.c_str());
    }
}

TEST(LoadYamlConfig, RejectsInvalidSloDurations) {
    for (const std::string& key : {"ttft", "tpot", "e2e"}) {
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

TEST(EffectiveMaxConsecutiveErrors, DefaultScalesWithClosedLoopConcurrencyOnly) {
    RunConfig cfg;
    cfg.concurrency = 8;
    EXPECT_EQ(effective_max_consecutive_errors(cfg), 100U);
    cfg.concurrency = 1000;
    EXPECT_EQ(effective_max_consecutive_errors(cfg), 2000U);
    cfg.mode = LoadMode::Poisson;
    EXPECT_EQ(effective_max_consecutive_errors(cfg), 100U);
}

TEST(EffectiveMaxConsecutiveErrors, ExplicitValueIsHonouredExactly) {
    RunConfig cfg;
    cfg.concurrency = 1000;
    cfg.max_consecutive_errors = 5;
    EXPECT_EQ(effective_max_consecutive_errors(cfg), 5U);
    cfg.max_consecutive_errors = 0;
    EXPECT_EQ(effective_max_consecutive_errors(cfg), 0U);
}
