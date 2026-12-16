#include <gtest/gtest.h>
#include <unistd.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <variant>
#include <vector>

#include "tokstress/cli.hpp"
#include "tokstress/diagnostics.hpp"

using namespace tokstress;
using namespace std::chrono_literals;

namespace {

/// A config file that is removed again at the end of the test.
class TempFile {
public:
    explicit TempFile(const std::string& content = "")
        : path_((std::filesystem::temp_directory_path() /
                 ("tokstress_cli_" + std::to_string(::getpid()) + "_" + std::to_string(next_++) +
                  ".toml"))
                    .string()) {
        std::ofstream(path_) << content;
    }
    TempFile(const TempFile&) = delete;
    TempFile& operator=(const TempFile&) = delete;
    ~TempFile() { std::filesystem::remove(path_); }

    [[nodiscard]] const std::string& path() const { return path_; }

private:
    static inline int next_ = 0;
    std::string path_;
};

std::variant<CommandLine, CommandLineExit> parse(std::vector<std::string> args) {
    args.insert(args.begin(), "tokstress");
    std::vector<const char*> argv;
    argv.reserve(args.size());
    for (const auto& arg : args) {
        argv.push_back(arg.c_str());
    }
    return parse_command_line(static_cast<int>(argv.size()), argv.data());
}

/// The parsed command line; fails the test if parsing stopped.
CommandLine parsed(const std::vector<std::string>& args) {
    auto result = parse(args);
    if (const auto* stop = std::get_if<CommandLineExit>(&result)) {
        ADD_FAILURE() << "parsing stopped with " << stop->exit_code << ": " << stop->output;
        return {};
    }
    return std::get<CommandLine>(result);
}

/// Why parsing stopped; fails the test unless it stopped with the usage exit code.
std::string error_of(const std::vector<std::string>& args) {
    auto result = parse(args);
    const auto* stop = std::get_if<CommandLineExit>(&result);
    if (stop == nullptr) {
        ADD_FAILURE() << "expected an error";
        return {};
    }
    EXPECT_EQ(stop->exit_code, exit_code::kUsage) << stop->output;
    return stop->output;
}

std::string config_error(const std::string& file_content) {
    const TempFile file(file_content);
    return error_of({"--config", file.path()});
}

/// Every setting different from its default.
const char* const kEveryKey = R"(
url = "https://example.com/v1"
model = "m"
backend = "openai_completions"
extra-body = '{"chat_template_kwargs": {"enable_thinking": false}}'
dump-stream = "dumps"
mode = "poisson"
concurrency = 7
rate = 7.5
duration = "45s"
warmup = "2s"
precise-timers = true
workers = 6
max-connections = 12
connect-concurrency = 24
max-idle = "7s"
pin-threads = true
seed = 123
workload = "jsonl"
dataset = "data.jsonl"
input-dist = "uniform"
input-mean = 64
input-spread = 8
input-min = 10
input-max = 200
output-dist = "normal"
output-mean = 32
output-spread = 4
output-min = 2
output-max = 300
prefix-groups = 3
prefix-tokens = 100
slo-ttft = "500ms"
slo-tpot = "50ms"
slo-e2e = "1s"
tokens-from = "usage_strict"
output-dir = "out"
progress = false
abort-after = "25s"
prewarm = false
connect-timeout = "3s"
first-byte-timeout = "15s"
ttft-timeout = "20s"
request-timeout = "90s"
drain-timeout = "10s"
sweep = "1:64:x2"
sweep-min-goodput = 0.8
sweep-plateau = 0.1
)";

RunConfig every_key_config() {
    RunConfig cfg;
    cfg.url = "https://example.com/v1";
    cfg.model = "m";
    cfg.backend = BackendKind::OpenAiCompletions;
    cfg.extra_body = R"({"chat_template_kwargs": {"enable_thinking": false}})";
    cfg.dump_stream = "dumps";
    cfg.mode = LoadMode::Poisson;
    cfg.concurrency = 7;
    cfg.rate_per_s = 7.5;
    cfg.duration = 45s;
    cfg.warmup = 2s;
    cfg.precise_timers = true;
    cfg.workers = 6;
    cfg.max_connections = 12;
    cfg.connect_concurrency = 24U;
    cfg.max_idle = 7s;
    cfg.pin_threads = true;
    cfg.seed = 123U;
    cfg.workload = WorkloadKind::JsonlReplay;
    cfg.dataset_path = "data.jsonl";
    cfg.input_len = {LengthDistKind::Uniform, 64.0, 8.0, 10, 200};
    cfg.output_len = {LengthDistKind::Normal, 32.0, 4.0, 2, 300};
    cfg.prefix_groups = 3;
    cfg.prefix_tokens = 100;
    cfg.slo = {500ms, 50ms, 1s};
    cfg.tokens_from = TokensFrom::UsageStrict;
    cfg.output_dir = "out";
    cfg.progress = false;
    cfg.abort_after = 25s;
    cfg.prewarm_connections = false;
    cfg.connect_timeout = 3s;
    cfg.first_byte_timeout = 15s;
    cfg.ttft_timeout = 20s;
    cfg.request_timeout = 90s;
    cfg.drain_timeout = 10s;
    cfg.sweep = {"1:64:x2", 0.8, 0.1};
    return cfg;
}

}  // namespace

TEST(CommandLine, NothingGivenMeansTheDefaults) {
    const auto command_line = parsed({});
    EXPECT_EQ(command_line.config, RunConfig{});
    EXPECT_TRUE(command_line.write_config.empty());
}

TEST(CommandLine, HelpAndVersionStopWithExitCodeZero) {
    for (const std::string flag : {"--help", "--version"}) {
        auto result = parse({flag});
        const auto* stop = std::get_if<CommandLineExit>(&result);
        ASSERT_NE(stop, nullptr) << flag;
        EXPECT_EQ(stop->exit_code, exit_code::kSuccess) << flag;
        EXPECT_NE(stop->output.find("tokstress"), std::string::npos) << flag;
    }
}

TEST(CommandLine, BadFlagValuesAreUsageErrorsNamingTheFlag) {
    EXPECT_NE(error_of({"--duration", "soon"}).find("--duration"), std::string::npos);
    EXPECT_NE(error_of({"--mode", "fast"}).find("closed_loop|poisson|constant_rate"),
              std::string::npos);
    EXPECT_NE(error_of({"--no-such-flag"}).find("--no-such-flag"), std::string::npos);
}

TEST(CommandLine, OldSpellingsOfChoicesStillWork) {
    EXPECT_EQ(parsed({"--mode", "closed-loop"}).config.mode, LoadMode::ClosedLoop);
    EXPECT_EQ(parsed({"--mode", "constant"}).config.mode, LoadMode::ConstantRate);
    EXPECT_EQ(parsed({"--backend", "openai-completions"}).config.backend,
              BackendKind::OpenAiCompletions);
}

TEST(CommandLine, EveryFlagSetsItsSetting) {
    // The same settings as kEveryKey, as flags.
    const auto config = parsed({"--url",
                                "https://example.com/v1",
                                "--model",
                                "m",
                                "--backend",
                                "openai_completions",
                                "--extra-body",
                                R"({"chat_template_kwargs": {"enable_thinking": false}})",
                                "--dump-stream",
                                "dumps",
                                "--mode",
                                "poisson",
                                "--concurrency",
                                "7",
                                "--rate",
                                "7.5",
                                "--duration",
                                "45s",
                                "--warmup",
                                "2s",
                                "--precise-timers",
                                "--workers",
                                "6",
                                "--max-connections",
                                "12",
                                "--connect-concurrency",
                                "24",
                                "--max-idle",
                                "7s",
                                "--pin-threads",
                                "--seed",
                                "123",
                                "--workload",
                                "jsonl",
                                "--dataset",
                                "data.jsonl",
                                "--input-dist",
                                "uniform",
                                "--input-mean",
                                "64",
                                "--input-spread",
                                "8",
                                "--input-min",
                                "10",
                                "--input-max",
                                "200",
                                "--output-dist",
                                "normal",
                                "--output-mean",
                                "32",
                                "--output-spread",
                                "4",
                                "--output-min",
                                "2",
                                "--output-max",
                                "300",
                                "--prefix-groups",
                                "3",
                                "--prefix-tokens",
                                "100",
                                "--slo-ttft",
                                "500ms",
                                "--slo-tpot",
                                "50ms",
                                "--slo-e2e",
                                "1s",
                                "--tokens-from",
                                "usage_strict",
                                "--output-dir",
                                "out",
                                "--no-progress",
                                "--abort-after",
                                "25s",
                                "--no-prewarm",
                                "--connect-timeout",
                                "3s",
                                "--first-byte-timeout",
                                "15s",
                                "--ttft-timeout",
                                "20s",
                                "--request-timeout",
                                "90s",
                                "--drain-timeout",
                                "10s",
                                "--sweep",
                                "1:64:x2",
                                "--sweep-min-goodput",
                                "0.8",
                                "--sweep-plateau",
                                "0.1"})
                            .config;
    EXPECT_EQ(config, every_key_config());
}

TEST(ConfigFile, EveryKeyIsAFlagNameAndSetsItsSetting) {
    const TempFile file(kEveryKey);
    EXPECT_EQ(parsed({"--config", file.path()}).config, every_key_config());
}

TEST(ConfigFile, FlagsWinOverTheFileWhichWinsOverTheDefaults) {
    const TempFile file(
        "model = \"from-file\"\nconcurrency = 7\nduration = \"45s\"\nprewarm = false\n"
        "slo-ttft = \"500ms\"\n");
    for (const bool flags_first : {false, true}) {
        std::vector<std::string> args = {"--config", file.path()};
        const std::vector<std::string> flags = {"--concurrency", "4", "--prewarm", "--slo-ttft",
                                                "1s"};
        args.insert(flags_first ? args.begin() : args.end(), flags.begin(), flags.end());
        const auto config = parsed(args).config;
        EXPECT_EQ(config.concurrency, 4U) << "the flag, wherever it is";
        EXPECT_TRUE(config.prewarm_connections) << "the flag";
        EXPECT_EQ(config.slo.ttft, 1s) << "the flag";
        EXPECT_EQ(config.model, "from-file") << "the file";
        EXPECT_EQ(config.duration, 45s) << "the file";
        EXPECT_EQ(config.url, RunConfig{}.url) << "the default";
        EXPECT_EQ(config.warmup, RunConfig{}.warmup) << "the default";
        EXPECT_FALSE(config.slo.tpot.has_value()) << "the default";
    }
}

TEST(ConfigFile, NegatedFlagNamesAndBareNumbersWork) {
    const TempFile file("no-progress = true\nno-prewarm = true\nduration = 45\n");
    const auto config = parsed({"--config", file.path()}).config;
    EXPECT_FALSE(config.progress);
    EXPECT_FALSE(config.prewarm_connections);
    EXPECT_EQ(config.duration, 45s) << "a bare number is seconds, as for the flag";
}

TEST(ConfigFile, ExtraBodyIsAJsonString) {
    const TempFile literal(R"(extra-body = '{"top_k": 20, "stop": ["a=b, c"]}')");
    EXPECT_EQ(parsed({"--config", literal.path()}).config.extra_body,
              R"({"top_k": 20, "stop": ["a=b, c"]})");
    const TempFile escaped(R"(extra-body = "{\"top_k\": 20}")");
    EXPECT_EQ(parsed({"--config", escaped.path()}).config.extra_body, R"({"top_k": 20})");
}

TEST(ConfigFile, RejectsTheApiKey) {
    for (const std::string key : {"api_key", "api-key"}) {
        const auto error = config_error(key + " = \"sk-secret\"\n");
        EXPECT_NE(error.find("$TOKSTRESS_API_KEY"), std::string::npos) << error;
        EXPECT_EQ(error.find("sk-secret"), std::string::npos) << "never echo the key";
    }
}

TEST(ConfigFile, RejectsKeysThatAreNotSettings) {
    EXPECT_NE(config_error("bogus = 1\n").find("unknown key 'bogus'"), std::string::npos);
    EXPECT_NE(config_error("pin_threads = true\n").find("did you mean 'pin-threads'?"),
              std::string::npos);
    EXPECT_NE(config_error("[slo]\nttft = \"1s\"\n").find("tables such as [slo]"),
              std::string::npos);
    for (const std::string key : {"config", "write-config", "help", "version"}) {
        EXPECT_NE(config_error(key + " = \"x\"\n").find("unknown key"), std::string::npos) << key;
    }
}

TEST(ConfigFile, RejectsBadValuesNamingTheKey) {
    for (const std::string key : {"duration", "warmup", "max-idle", "slo-ttft", "slo-tpot",
                                  "slo-e2e", "abort-after", "connect-timeout", "first-byte-timeout",
                                  "ttft-timeout", "request-timeout", "drain-timeout"}) {
        EXPECT_NE(config_error(key + " = \"soon\"\n").find("--" + key), std::string::npos) << key;
    }
    for (const std::string key :
         {"backend", "mode", "workload", "input-dist", "output-dist", "tokens-from"}) {
        EXPECT_NE(config_error(key + " = \"nope\"\n").find("is not one of"), std::string::npos)
            << key;
    }
    EXPECT_NE(config_error("concurrency = \"many\"\n").find("--concurrency"), std::string::npos);
}

TEST(ConfigFile, MissingFileIsAnError) {
    EXPECT_NE(error_of({"--config", "/no/such/tokstress.toml"}).find("/no/such/tokstress.toml"),
              std::string::npos);
}

TEST(WriteConfig, TheWrittenFileReproducesTheConfiguration) {
    const TempFile every(kEveryKey);
    const TempFile some("model = \"m\"\nslo-tpot = \"50ms\"\n");
    const std::vector<std::vector<std::string>> cases = {
        {},  // defaults only: unset settings (seed, SLOs) must stay unset
        {"--config", every.path()},
        {"--config", some.path(), "--mode", "constant_rate", "--rate", "3", "--warmup", "1.5ms",
         "--no-progress", "--extra-body", R"({"a": "x, y=z", "b": [1, 2]})"},
    };
    for (const auto& args : cases) {
        auto with_write = args;
        with_write.insert(with_write.end(), {"--write-config", "out.toml"});
        const auto command_line = parsed(with_write);
        EXPECT_EQ(command_line.write_config, "out.toml");
        const std::string text = config_file(command_line.config);
        const TempFile written(text);
        const auto reread = parsed({"--config", written.path()}).config;
        EXPECT_EQ(reread, command_line.config) << text;
        EXPECT_EQ(config_file(reread), text);
    }
}

TEST(WriteConfig, ARunsSeedIsWrittenSoThatTheFileRepeatsTheRun) {
    RunConfig config;
    resolve_seed(config);
    const TempFile written(config_file(config));
    EXPECT_EQ(parsed({"--config", written.path()}).config.seed, config.seed);
}

TEST(WriteConfig, HasEverySettingAndNeverTheApiKey) {
    RunConfig config;
    config.api_key = "sk-never-written";
    const auto text = config_file(config);
    EXPECT_EQ(text.find("sk-never-written"), std::string::npos);
    for (const std::string key :
         {"url=", "model=", "concurrency=", "slo-ttft=", "prewarm=true", "progress=true",
          "drain-timeout=\"30s\"", "input-dist=\"fixed\"", "sweep=\"\"", "sweep-plateau=0.05"}) {
        EXPECT_NE(text.find("\n" + key), std::string::npos) << key;
    }
    EXPECT_EQ(text.find("\napi"), std::string::npos);
    EXPECT_EQ(text.find("\nconfig="), std::string::npos);
    EXPECT_EQ(text.find("\nwrite-config="), std::string::npos);
}

// ---- Length bounds: which maxima count as given

TEST(LengthBounds, AMaxNotGivenIsRaisedToFitTheFlagsAndNoted) {
    const auto command_line = parsed({"--input-mean", "16384", "--output-dist", "uniform",
                                      "--output-mean", "4000", "--output-spread", "1000"});
    EXPECT_EQ(command_line.config.input_len.max_tokens, 16384U);
    EXPECT_EQ(command_line.config.output_len.max_tokens, 5000U);
    EXPECT_EQ(command_line.notes,
              (std::vector<std::string>{
                  "--input-max raised from 4096 to 16384 to fit --input-mean",
                  "--output-max raised from 4096 to 5000 to fit --output-mean/--output-spread"}));
}

TEST(LengthBounds, NothingIsRaisedOrNotedWhenTheDefaultsFit) {
    EXPECT_TRUE(parsed({}).notes.empty());
    EXPECT_TRUE(parsed({"--input-mean", "4096"}).notes.empty());
}

TEST(LengthBounds, AGivenMaxStaysForValidateToJudge) {
    const auto command_line =
        parsed({"--input-mean", "16384", "--input-max", "4096", "--output-max", "100"});
    EXPECT_TRUE(command_line.notes.empty());
    EXPECT_EQ(command_line.config.input_len.max_tokens, 4096U);
    EXPECT_EQ(command_line.config.output_len.max_tokens, 100U);
    RunConfig cfg = command_line.config;
    cfg.model = "m";
    const auto problems = validate(cfg);
    ASSERT_EQ(problems.size(), 2U);
    EXPECT_NE(problems[0].find("--input-mean (16384) is above --input-max (4096)"),
              std::string::npos);
    EXPECT_NE(problems[1].find("--output-mean (128) is above --output-max (100)"),
              std::string::npos);
}

TEST(LengthBounds, AConfigFileKeyCountsAsGiven) {
    // As in a config.toml written by an earlier version, which has every key.
    const TempFile with_max("input-mean = 16384\ninput-max = 4096\n");
    const auto kept = parsed({"--config", with_max.path()});
    EXPECT_TRUE(kept.notes.empty());
    EXPECT_EQ(kept.config.input_len.max_tokens, 4096U);

    const TempFile without_max("input-mean = 16384\noutput-mean = 8000\n");
    const auto raised = parsed({"--config", without_max.path()});
    EXPECT_EQ(raised.config.input_len.max_tokens, 16384U);
    EXPECT_EQ(raised.config.output_len.max_tokens, 8000U);
    EXPECT_EQ(raised.notes.size(), 2U);

    const auto flag_over_file = parsed({"--config", with_max.path(), "--input-max", "20000"});
    EXPECT_EQ(flag_over_file.config.input_len.max_tokens, 20000U);
}

TEST(LengthBounds, ARunsConfigTomlRecordsTheRaisedMaxAndRepeatsTheRun) {
    const auto command_line = parsed({"--input-mean", "16384"});
    const std::string text = config_file(command_line.config);
    EXPECT_NE(text.find("\ninput-max=16384\n"), std::string::npos) << text;
    const TempFile written(text);
    const auto reread = parsed({"--config", written.path()});
    EXPECT_EQ(reread.config, command_line.config);
    EXPECT_TRUE(reread.notes.empty()) << "the file gives the max now";
}

// ---- --write-config: a template whose maxima follow an edited mean

namespace {

/// `text` with its one `key=...` line replaced by `key=value`; fails the test if there is none.
std::string with_line(std::string text, const std::string& key, const std::string& value) {
    const auto at = text.find("\n" + key + "=");
    if (at == std::string::npos) {
        ADD_FAILURE() << "no " << key << " line in " << text;
        return text;
    }
    const auto end = text.find('\n', at + 1);
    return text.replace(at + 1, end - at - 1, key + "=" + value);
}

}  // namespace

TEST(ConfigTemplate, CommentsOutAMaxNotGivenAndKeepsAGivenOne) {
    const auto defaults = parsed({});
    const std::string text = config_template(defaults.config, defaults.given);
    EXPECT_NE(text.find("\n# input-max=4096 (leave out: raised to fit input-mean/spread; set: a "
                        "hard cap)\n"),
              std::string::npos)
        << text;
    EXPECT_NE(text.find("\n# output-max=4096 (leave out: raised to fit output-mean/spread; set: a "
                        "hard cap)\n"),
              std::string::npos);
    EXPECT_EQ(text.find("\ninput-max="), std::string::npos);
    EXPECT_EQ(text.find("\noutput-max="), std::string::npos);

    const auto given = parsed({"--input-max", "8000"});
    const std::string kept = config_template(given.config, given.given);
    EXPECT_NE(kept.find("\ninput-max=8000\n"), std::string::npos) << "the user's own cap";
    EXPECT_NE(kept.find("\n# output-max=4096 "), std::string::npos);

    EXPECT_NE(config_file(defaults.config).find("\ninput-max=4096\n"), std::string::npos)
        << "a run's config.toml keeps the actual value";
}

TEST(ConfigTemplate, ReadBackUneditedItGivesTheSameSettings) {
    for (const auto& args : std::vector<std::vector<std::string>>{
             {},
             {"--input-mean", "16384"},  // raised: fitted again to the same mean
             {"--input-max", "8000", "--output-dist", "uniform", "--output-spread", "50"}}) {
        const auto command_line = parsed(args);
        const TempFile written(config_template(command_line.config, command_line.given));
        EXPECT_EQ(parsed({"--config", written.path()}).config, command_line.config);
    }
}

// Every number as it is: CLI11's default 6 significant digits would write 1234567 as 1.23457e+06
// and 1/3 as 0.333333, so the file would not repeat the run.
TEST(WriteConfig, EveryNumberReadsBackExactlyFromTheRecordAndTheTemplate) {
    RunConfig cfg = every_key_config();
    cfg.input_len = {LengthDistKind::Normal, 1234567.0, 0.1 + 0.2, 3, 4'000'000};
    cfg.output_len = {LengthDistKind::Uniform, 4096.5, 1.0 / 3.0, 7, 8191};
    cfg.rate_per_s = 2.0 / 3.0;
    cfg.sweep = {"0.5:12.5:+0.25", 0.123456789012345, 1e-9};
    cfg.duration = 61'234'567'891ns;
    cfg.warmup = 1ns;
    cfg.slo = {123'456'789ns, 1'000'001ns, 9'999'999'999ns};
    cfg.request_timeout = 0s;
    cfg.seed = std::uint64_t{1} << 52U;

    const TempFile record(config_file(cfg));
    EXPECT_EQ(parsed({"--config", record.path()}).config, cfg) << config_file(cfg);

    // A template with both maxima given writes them, and reads back the same.
    const TempFile both(config_template(cfg, {.input_max = true, .output_max = true}));
    EXPECT_EQ(parsed({"--config", both.path()}).config, cfg);

    // One without them comments the maxima out; read back, they are fitted to the same lengths.
    RunConfig fitted = cfg;
    fitted.input_len.max_tokens = 4096;
    fitted.output_len.max_tokens = 4096;
    (void)fit_length_bounds(fitted, {});
    const TempFile none(config_template(fitted, {}));
    EXPECT_EQ(parsed({"--config", none.path()}).config, fitted);
}

TEST(ConfigTemplate, ARaisedMeanInTheFileRaisesTheMaxAndIsValid) {
    const auto defaults = parsed({});
    const std::string text = config_template(defaults.config, defaults.given);
    const TempFile edited(with_line(with_line(text, "input-mean", "16384"), "output-mean", "6000"));
    const auto command_line = parsed({"--config", edited.path(), "--model", "m"});
    EXPECT_EQ(command_line.config.input_len.max_tokens, 16384U);
    EXPECT_EQ(command_line.config.output_len.max_tokens, 6000U);
    EXPECT_EQ(command_line.notes.size(), 2U);
    EXPECT_TRUE(validate(command_line.config).empty());

    const TempFile record(with_line(config_file(defaults.config), "input-mean", "16384"));
    RunConfig from_record = parsed({"--config", record.path()}).config;
    from_record.model = "m";
    ASSERT_EQ(validate(from_record).size(), 1U) << "a run's config.toml gives the max: an error";
    EXPECT_NE(validate(from_record)[0].find("--input-max (4096)"), std::string::npos);
}

TEST(UsageErrorMessage, PrefixesTheErrorAndPointsToHelp) {
    EXPECT_EQ(tokstress::usage_error_message("Could not convert: --concurrency = abc"),
              "tokstress: error: Could not convert: --concurrency = abc\n"
              "Run with --help for more information.\n");
}

TEST(UsageErrorMessage, DoesNotRepeatTheProgramNameOrKeepTrailingNewlines) {
    EXPECT_EQ(tokstress::usage_error_message("tokstress: unexpected --bogus\n"),
              "tokstress: error: unexpected --bogus\nRun with --help for more information.\n");
}
