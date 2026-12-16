#include <gtest/gtest.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "tokstress/cli.hpp"
#include "tokstress/config.hpp"
#include "tokstress/engine/engine.hpp"
#include "tokstress/engine/sweep_runner.hpp"
#include "tokstress/report/json_summary_reporter.hpp"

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

TEST(ParseDuration, ReadsEveryWrittenDurationBackToTheNanosecond) {
    using namespace std::chrono_literals;
    // Rounded, not truncated: 1.000001 is 1.0000009999... in binary.
    EXPECT_EQ(parse_duration("1.000001ms"), Duration(1'000'001ns));
    for (const Duration d :
         {Duration(1ns), Duration(999ns), Duration(1'000'001ns), Duration(123'456'789ns),
          Duration(9'999'999'999ns), Duration(std::chrono::hours(24) + 1ns)}) {
        EXPECT_EQ(parse_duration(format_duration(d)), d) << format_duration(d);
    }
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

TEST(Validate, AnUnusableUrlIsAUsageErrorWithTheParsersReason) {
    RunConfig cfg = minimal_valid_config();
    cfg.url = "http://localhost:0/v1";
    const auto problems = validate(cfg);
    ASSERT_EQ(problems.size(), 1U);
    EXPECT_EQ(problems[0],
              "--url: invalid URL http://localhost:0/v1: the port must be a number from 1 to "
              "65535, not '0'");
    cfg.url = "http://[::1]:8000/v1";
    EXPECT_TRUE(validate(cfg).empty()) << "IPv6 in brackets is fine";
    for (const char* url : {"http://user:pw@localhost:8000/v1", "http://localhost:8000/v1?a=b",
                            "http://localhost:8000/v1#f"}) {
        cfg.url = url;
        const auto rejected = validate(cfg);
        ASSERT_EQ(rejected.size(), 1U) << url;
        EXPECT_TRUE(rejected[0].starts_with("--url: invalid URL ")) << rejected[0];
    }
}

TEST(Validate, ASpreadMustNotBeNegative) {
    for (const auto kind : {LengthDistKind::Uniform, LengthDistKind::Normal}) {
        RunConfig cfg = minimal_valid_config();
        cfg.input_len.kind = kind;
        cfg.input_len.spread = -5;
        cfg.output_len.kind = kind;
        cfg.output_len.spread = -0.5;
        const auto problems = validate(cfg);
        ASSERT_EQ(problems.size(), 2U);
        EXPECT_EQ(problems[0], "--input-spread must be >= 0, not -5");
        EXPECT_EQ(problems[1], "--output-spread must be >= 0, not -0.5");
        cfg.input_len.spread = 0;
        cfg.output_len.spread = 0;
        EXPECT_TRUE(validate(cfg).empty()) << "a spread of 0 is a fixed length, not an error";
    }
}

TEST(Validate, TheRateMustBeAFiniteNumberAboveZero) {
    for (const auto mode : {LoadMode::Poisson, LoadMode::ConstantRate}) {
        for (const double rate :
             {0.0, -1.0, std::numeric_limits<double>::quiet_NaN(),
              std::numeric_limits<double>::infinity(), -std::numeric_limits<double>::infinity()}) {
            SCOPED_TRACE(rate);
            RunConfig cfg = minimal_valid_config();
            cfg.mode = mode;
            cfg.rate_per_s = rate;
            const auto problems = validate(cfg);
            ASSERT_EQ(problems.size(), 1U);
            EXPECT_EQ(problems[0],
                      "--rate must be a finite number > 0 in poisson and constant_rate mode");
        }
    }
}

TEST(Validate, TheSweepPlateauMustBeFinite) {
    RunConfig cfg = minimal_valid_config();
    cfg.sweep.levels = "1,2";
    for (const double plateau : {std::numeric_limits<double>::infinity(),
                                 std::numeric_limits<double>::quiet_NaN(), -0.1}) {
        cfg.sweep.plateau = plateau;
        const auto problems = validate(cfg);
        ASSERT_EQ(problems.size(), 1U) << plateau;
        EXPECT_EQ(problems[0], "--sweep-plateau must be a finite number >= 0");
    }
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

// --- seeds that every reader keeps exactly ---------------------------------------------------

TEST(Seed, RandomSeedsStayBelow2To53AndUseTheRange) {
    std::uint64_t highest = 0;
    for (int i = 0; i < 100'000; ++i) {
        const auto seed = random_seed();
        ASSERT_LT(seed, kRandomSeedLimit);
        highest = std::max(highest, seed);
    }
    EXPECT_GT(highest, kRandomSeedLimit / 2) << "drawn from the whole range, not a corner of it";
    RunConfig cfg;
    resolve_seed(cfg);
    ASSERT_TRUE(cfg.seed.has_value());
    EXPECT_LT(*cfg.seed, kExactSeedLimit);
    EXPECT_TRUE(cfg.seed_random);
}

TEST(Seed, EverySweepLevelsSeedStaysBelow2To53) {
    // The largest random base with the most levels a sweep can have.
    RunConfig base;
    base.output_dir = "out";
    base.seed = kRandomSeedLimit - 1;
    std::vector<double> levels;
    for (std::size_t i = 1; i <= kMaxSweepLevels; ++i) {
        levels.push_back(static_cast<double>(i));
    }
    for (std::size_t i = 0; i < levels.size(); ++i) {
        EXPECT_LT(*engine::step_config(base, levels, i).seed, kExactSeedLimit) << "level " << i;
    }
    for (int i = 0; i < 10'000; ++i) {
        base.seed = random_seed();
        EXPECT_LT(*engine::step_config(base, levels, levels.size() - 1).seed, kExactSeedLimit);
    }
}

TEST(Seed, ConfigTomlReadsBackTheSameSeed) {
    const auto path = std::filesystem::temp_directory_path() /
                      ("tokstress_seed_" + std::to_string(::getpid()) + ".toml");
    // Below 2^53, at the limit, and above 2^63 (still exact in tokstress, with a warning).
    for (const std::uint64_t seed : {std::uint64_t{0}, kRandomSeedLimit - 1, random_seed(),
                                     kExactSeedLimit, std::uint64_t{16317566162180497342ULL}}) {
        RunConfig cfg;
        cfg.url = "http://localhost:8000/v1";
        cfg.model = "m";
        cfg.seed = seed;
        std::ofstream(path) << config_file(cfg);
        const std::string config_arg = path.string();
        const char* argv[] = {"tokstress", "--config", config_arg.c_str()};
        const auto parsed = parse_command_line(3, argv);
        ASSERT_TRUE(std::holds_alternative<CommandLine>(parsed));
        EXPECT_EQ(std::get<CommandLine>(parsed).config.seed, seed);
    }
    std::filesystem::remove(path);
}

TEST(Seed, SummaryJsonKeepsTheSeedThroughADouble) {
    // What JavaScript's JSON.parse and jq do with the number: read it as a double.
    const auto dir = std::filesystem::temp_directory_path() /
                     ("tokstress_seed_json_" + std::to_string(::getpid()));
    RunConfig cfg;
    cfg.output_dir = dir.string();
    report::JsonSummaryReporter reporter;
    reporter.on_run_start(cfg);
    for (int i = 0; i < 1'000; ++i) {
        stats::RunSummary summary;
        summary.seed = i == 0 ? kRandomSeedLimit - 1 : random_seed();
        reporter.on_finish(summary, {});
        std::ifstream file(dir / "summary.json");
        const auto doc = nlohmann::json::parse(file);
        const auto as_double = doc["seed"].get<double>();
        EXPECT_EQ(static_cast<std::uint64_t>(as_double), summary.seed);
    }
    std::filesystem::remove_all(dir);
}

TEST(Seed, WarnsFrom2To53OnAndNamesTheReaders) {
    RunConfig cfg;
    cfg.seed = kExactSeedLimit - 1;
    EXPECT_FALSE(seed_warning(cfg).has_value()) << "2^53 - 1 is exact everywhere";
    cfg.seed = kExactSeedLimit;
    const auto at_limit = seed_warning(cfg);
    ASSERT_TRUE(at_limit.has_value());
    EXPECT_NE(at_limit->find("JSON.parse"), std::string::npos) << *at_limit;
    EXPECT_NE(at_limit->find("jq"), std::string::npos);
    EXPECT_EQ(at_limit->find("TOML"), std::string::npos) << "below 2^63 config.toml is valid";
    cfg.seed = 16317566162180497342ULL;
    const auto above_2_63 = seed_warning(cfg);
    ASSERT_TRUE(above_2_63.has_value());
    EXPECT_NE(above_2_63->find("not valid TOML"), std::string::npos) << *above_2_63;
    EXPECT_NE(above_2_63->find("--seed 16317566162180497342"), std::string::npos);
    cfg.seed = std::numeric_limits<std::uint64_t>::max();
    EXPECT_TRUE(seed_warning(cfg).has_value()) << "no overflow at the top";

    cfg.seed_random = true;  // a drawn seed never warns (and is below the limit anyway)
    EXPECT_FALSE(seed_warning(cfg).has_value());
}

TEST(Seed, ASweepWarnsWhenItsLastLevelReaches2To53) {
    RunConfig cfg;
    cfg.sweep.levels = "1,2,4";  // seeds: seed, seed + 1, seed + 2
    cfg.seed = kExactSeedLimit - 3;
    EXPECT_FALSE(seed_warning(cfg).has_value()) << "the last level's seed is 2^53 - 1";
    cfg.seed = kExactSeedLimit - 2;
    const auto warning = seed_warning(cfg);
    ASSERT_TRUE(warning.has_value());
    EXPECT_NE(warning->find("the sweep's last level the seed 9007199254740992"), std::string::npos)
        << *warning;
}

// ---- Length bounds: a mean outside [min, max] is never clamped silently

namespace {

LengthDistribution dist_of(LengthDistKind kind, double mean, double spread = 0.0) {
    LengthDistribution dist;
    dist.kind = kind;
    dist.mean = mean;
    dist.spread = spread;
    return dist;
}

}  // namespace

TEST(LengthUpperEnd, IsTheLongestLengthEachKindAsksFor) {
    EXPECT_EQ(length_upper_end(dist_of(LengthDistKind::Fixed, 16384, 999)), 16384.0)
        << "fixed ignores the spread";
    EXPECT_EQ(length_upper_end(dist_of(LengthDistKind::Uniform, 8320, 8064)), 16384.0);
    EXPECT_EQ(length_upper_end(dist_of(LengthDistKind::Normal, 4000, 500)), 5500.0)
        << "mean + 3 standard deviations";
    EXPECT_EQ(length_upper_end(dist_of(LengthDistKind::Fixed, 4096.2)), 4097.0) << "rounded up";
    EXPECT_EQ(length_upper_end(dist_of(LengthDistKind::Uniform, 100, -50)), 100.0)
        << "a negative spread adds nothing";
}

TEST(FitLengthBounds, RaisesAMaxNotGivenToFitTheMeanAndSaysSo) {
    RunConfig cfg = minimal_valid_config();
    cfg.input_len = dist_of(LengthDistKind::Fixed, 16384);
    const auto notes = fit_length_bounds(cfg, {});
    EXPECT_EQ(cfg.input_len.max_tokens, 16384U);
    ASSERT_EQ(notes.size(), 1U);
    EXPECT_EQ(notes[0], "--input-max raised from 4096 to 16384 to fit --input-mean");
    EXPECT_TRUE(validate(cfg).empty()) << "the raised max fits the mean";
}

TEST(FitLengthBounds, FitsTheSpreadOfUniformAndNormalAndOutputsToo) {
    RunConfig cfg;
    cfg.input_len = dist_of(LengthDistKind::Uniform, 4000, 1000);  // mean below the max
    cfg.output_len = dist_of(LengthDistKind::Normal, 6000, 1000);
    const auto notes = fit_length_bounds(cfg, {});
    EXPECT_EQ(cfg.input_len.max_tokens, 5000U) << "the upper half of the uniform is not cut";
    EXPECT_EQ(cfg.output_len.max_tokens, 9000U);
    ASSERT_EQ(notes.size(), 2U);
    EXPECT_EQ(notes[0], "--input-max raised from 4096 to 5000 to fit --input-mean/--input-spread");
    EXPECT_EQ(notes[1],
              "--output-max raised from 4096 to 9000 to fit --output-mean/--output-spread");
}

TEST(FitLengthBounds, LeavesAGivenMaxOrOneThatAlreadyFitsAlone) {
    RunConfig cfg;
    cfg.input_len = dist_of(LengthDistKind::Fixed, 16384);
    cfg.output_len = dist_of(LengthDistKind::Fixed, 16384);
    EXPECT_TRUE(fit_length_bounds(cfg, {.input_max = true, .output_max = true}).empty());
    EXPECT_EQ(cfg.input_len.max_tokens, 4096U);
    EXPECT_EQ(cfg.output_len.max_tokens, 4096U);

    RunConfig defaults;
    EXPECT_TRUE(fit_length_bounds(defaults, {}).empty()) << "128 fits in 4096";
    EXPECT_EQ(defaults, RunConfig{});

    RunConfig at_the_max;
    at_the_max.input_len = dist_of(LengthDistKind::Fixed, 4096);
    EXPECT_TRUE(fit_length_bounds(at_the_max, {}).empty()) << "exactly the max fits";

    RunConfig only_input_given;
    only_input_given.input_len = dist_of(LengthDistKind::Fixed, 8000);
    only_input_given.output_len = dist_of(LengthDistKind::Fixed, 8000);
    EXPECT_EQ(fit_length_bounds(only_input_given, {.input_max = true}).size(), 1U);
    EXPECT_EQ(only_input_given.input_len.max_tokens, 4096U);
    EXPECT_EQ(only_input_given.output_len.max_tokens, 8000U);
}

TEST(FitLengthBounds, AHugeMeanIsCappedAtTheLargestMax) {
    RunConfig cfg = minimal_valid_config();
    cfg.input_len = dist_of(LengthDistKind::Fixed, 1e12);
    ASSERT_EQ(fit_length_bounds(cfg, {}).size(), 1U);
    EXPECT_EQ(cfg.input_len.max_tokens, kMaxTokens) << "raised no further than the limit";
    const auto problems = validate(cfg);
    ASSERT_EQ(problems.size(), 1U) << "the limit, not also --input-max";
    EXPECT_EQ(problems[0],
              "--input-mean (1000000000000) is above the 16777216-token limit: lower --input-mean");
}

// ---- The ceiling on lengths: 2^24 tokens

namespace {

[[nodiscard]] std::vector<std::string> problems_with(const std::function<void(RunConfig&)>& set) {
    RunConfig cfg = minimal_valid_config();
    set(cfg);
    (void)fit_length_bounds(cfg, {});
    return validate(cfg);
}

}  // namespace

TEST(Validate, TheTokenLimitIsTwoToThe24) {
    EXPECT_EQ(kMaxTokens, 16'777'216U);
}

TEST(Validate, EachLengthJustAtTheLimitIsAccepted) {
    constexpr double limit = kMaxTokens;
    for (const auto& set : std::vector<std::function<void(RunConfig&)>>{
             [](RunConfig& c) { c.input_len.mean = limit; },
             [](RunConfig& c) { c.output_len.mean = limit; },
             [](RunConfig& c) { c.input_len = dist_of(LengthDistKind::Uniform, limit - 10, 10); },
             [](RunConfig& c) { c.input_len = dist_of(LengthDistKind::Normal, limit - 30, 10); },
             [](RunConfig& c) {
                 c.input_len.max_tokens = kMaxTokens;
                 c.output_len.max_tokens = kMaxTokens;
             },
             [](RunConfig& c) {
                 c.prefix_groups = 1;
                 c.prefix_tokens = kMaxTokens;
             }}) {
        EXPECT_TRUE(problems_with(set).empty());
    }
}

TEST(Validate, EachLengthJustAboveTheLimitIsAnErrorNamingItsFlag) {
    constexpr double above = kMaxTokens + 1.0;
    const std::vector<std::pair<std::function<void(RunConfig&)>, std::string>> cases = {
        {[](RunConfig& c) { c.input_len.mean = above; },
         "--input-mean (16777217) is above the 16777216-token limit: lower --input-mean"},
        {[](RunConfig& c) { c.output_len.mean = above; },
         "--output-mean (16777217) is above the 16777216-token limit: lower --output-mean"},
        {[](RunConfig& c) { c.input_len = dist_of(LengthDistKind::Uniform, kMaxTokens - 10, 11); },
         "the upper end of --input-mean/--input-spread (mean + spread = 16777217) is above the "
         "16777216-token limit: lower --input-spread or --input-mean"},
        {[](RunConfig& c) { c.output_len = dist_of(LengthDistKind::Normal, kMaxTokens - 30, 11); },
         "the upper end of --output-mean/--output-spread (mean + 3 x spread = 16777219) is above "
         "the 16777216-token limit: lower --output-spread or --output-mean"},
        {[](RunConfig& c) { c.input_len.min_tokens = kMaxTokens + 1; },
         "--input-min (16777217) is above the 16777216-token limit: lower --input-min"},
        {[](RunConfig& c) { c.output_len.max_tokens = kMaxTokens + 1; },
         "--output-max (16777217) is above the 16777216-token limit: lower --output-max"},
        {[](RunConfig& c) {
             c.prefix_groups = 1;
             c.prefix_tokens = kMaxTokens + 1;
         },
         "--prefix-tokens (16777217) is above the 16777216-token limit: lower --prefix-tokens"},
    };
    for (const auto& [set, message] : cases) {
        const auto problems = problems_with(set);
        EXPECT_NE(std::find(problems.begin(), problems.end(), message), problems.end()) << message;
    }
}

TEST(Validate, NanAndInfinityAreNotLengths) {
    for (const double bad :
         {std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity()}) {
        const auto mean = problems_with([bad](RunConfig& c) { c.input_len.mean = bad; });
        ASSERT_EQ(mean.size(), 1U);
        EXPECT_EQ(mean[0], "--input-mean must be a finite number of tokens");
        const auto spread = problems_with(
            [bad](RunConfig& c) { c.output_len = dist_of(LengthDistKind::Normal, 100, bad); });
        ASSERT_EQ(spread.size(), 1U);
        EXPECT_EQ(spread[0], "--output-spread must be a finite number of tokens");
    }
}

TEST(Validate, ExtremeMeansAreAboveTheLimitWithoutOverflow) {
    for (const double mean : {4294967295.0, 4294967296.0, 1e300}) {
        const auto problems = problems_with([mean](RunConfig& c) { c.input_len.mean = mean; });
        ASSERT_EQ(problems.size(), 1U) << mean;
        EXPECT_NE(problems[0].find("is above the 16777216-token limit"), std::string::npos)
            << problems[0];
    }
}

TEST(Validate, AGivenMaxBelowTheMeanIsAnErrorNamingBothFlags) {
    RunConfig cfg = minimal_valid_config();
    cfg.input_len = dist_of(LengthDistKind::Fixed, 16384);
    cfg.output_len = dist_of(LengthDistKind::Fixed, 5000);
    cfg.output_len.max_tokens = 4096;
    const auto problems = validate(cfg);
    ASSERT_EQ(problems.size(), 2U);
    EXPECT_EQ(problems[0],
              "--input-mean (16384) is above --input-max (4096): raise --input-max or lower "
              "--input-mean");
    EXPECT_EQ(problems[1],
              "--output-mean (5000) is above --output-max (4096): raise --output-max or lower "
              "--output-mean");
}

TEST(Validate, AMaxBetweenTheMeanAndTheUpperEndIsTheUsersChoice) {
    RunConfig cfg = minimal_valid_config();
    cfg.input_len = dist_of(LengthDistKind::Uniform, 3000, 2000);  // asks for up to 5000
    EXPECT_TRUE(validate(cfg).empty()) << "the tail above 4096 is cut, as the max says";
}

TEST(Validate, AMinAboveTheMeanIsAnErrorNamingBothFlags) {
    RunConfig cfg = minimal_valid_config();
    cfg.input_len = dist_of(LengthDistKind::Fixed, 8);
    cfg.input_len.min_tokens = 64;
    cfg.output_len = dist_of(LengthDistKind::Fixed, 0.5);  // below the default min of 1
    const auto problems = validate(cfg);
    ASSERT_EQ(problems.size(), 2U);
    EXPECT_EQ(
        problems[0],
        "--input-mean (8) is below --input-min (64): lower --input-min or raise --input-mean");
    EXPECT_EQ(problems[1],
              "--output-mean (0.5) is below --output-min (1): lower --output-min or raise "
              "--output-mean");
}

TEST(Validate, AMeanAtEitherBoundIsValid) {
    RunConfig cfg = minimal_valid_config();
    cfg.input_len = dist_of(LengthDistKind::Fixed, 64);
    cfg.input_len.min_tokens = 64;
    cfg.output_len = dist_of(LengthDistKind::Fixed, 4096);
    EXPECT_TRUE(validate(cfg).empty());
}
