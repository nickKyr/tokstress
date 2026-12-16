#include <gtest/gtest.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <nlohmann/json.hpp>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "tokstress/engine/prompt_memory.hpp"
#include "tokstress/mock/mock_server.hpp"

// Exercises src/main.cpp itself (the only file not reachable through the library's own API) by
// running the actual compiled CLI binary as a subprocess. TOKSTRESS_CLI_PATH is injected by
// tests/CMakeLists.txt from the real build, so this always runs the binary this build just
// produced, not a stale one.

namespace {

/// Runs the CLI with `args`, and `env` (`NAME=value ...`) added to its environment.
[[nodiscard]] int run_cli(const std::string& args, const std::string& log_path,
                          const std::string& env = "") {
    const std::string command =
        env + " \"" + TOKSTRESS_CLI_PATH + "\" " + args + " > \"" + log_path + "\" 2>&1";
    const int status = std::system(command.c_str());
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

/// Like `run_cli`, but kills the CLI after `seconds`, so that a hang fails the test (as exit code
/// 143, SIGTERM) instead of hanging it.
[[nodiscard]] int run_cli_within(int seconds, const std::string& args,
                                 const std::string& log_path) {
    const std::string command = "\"" + std::string(TOKSTRESS_CLI_PATH) + "\" " + args + " > \"" +
                                log_path + "\" 2>&1 & p=$!; (sleep " + std::to_string(seconds) +
                                "; kill $p 2>/dev/null) & w=$!; wait $p; s=$?; kill $w " +
                                "2>/dev/null; exit $s";
    const int status = std::system(command.c_str());
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

std::string temp_log_path() {
    return (std::filesystem::temp_directory_path() /
            ("tokstress_cli_test_" + std::to_string(::getpid()) + ".log"))
        .string();
}

}  // namespace

TEST(CliSubprocess, HelpExitsZero) {
    const std::string log = temp_log_path();
    EXPECT_EQ(run_cli("--help", log), 0);
    std::ifstream file(log);
    const std::string contents((std::istreambuf_iterator<char>(file)),
                               std::istreambuf_iterator<char>());
    EXPECT_NE(contents.find("--first-byte-timeout"), std::string::npos);
    EXPECT_NE(contents.find("first content token"), std::string::npos);
    std::filesystem::remove(log);
}

TEST(CliSubprocess, VersionPrintsTheProjectVersion) {
    const std::string log = temp_log_path();
    EXPECT_EQ(run_cli("--version", log), 0);
    std::ifstream file(log);
    std::string first_line;
    std::getline(file, first_line);
    // project(VERSION) in CMakeLists.txt, which the wheel's version is read from too.
    EXPECT_EQ(first_line, std::string("tokstress ") + TOKSTRESS_EXPECTED_VERSION);
    std::filesystem::remove(log);
}

TEST(CliSubprocess, MissingModelFailsValidationWithExitTwo) {
    const std::string log = temp_log_path();
    EXPECT_EQ(run_cli("--url http://localhost:1", log), 2);
    std::ifstream file(log);
    const std::string contents((std::istreambuf_iterator<char>(file)),
                               std::istreambuf_iterator<char>());
    EXPECT_NE(contents.find("invalid configuration"), std::string::npos);
    std::filesystem::remove(log);
}

TEST(CliSubprocess, ConnectionRefusedExitsOneWithAClearError) {
    const std::string log = temp_log_path();
    const int status = run_cli(
        "--url http://127.0.0.1:1 --model m --concurrency 2 --duration 300ms "
        "--connect-timeout 500ms --no-progress",
        log);
    EXPECT_EQ(status, 1);
    std::ifstream file(log);
    const std::string contents((std::istreambuf_iterator<char>(file)),
                               std::istreambuf_iterator<char>());
    EXPECT_NE(contents.find("error: cannot connect to http://127.0.0.1:1"), std::string::npos)
        << contents;
    std::filesystem::remove(log);
}

TEST(CliSubprocess, AbortAfterExitsOneWithAClearErrorAndPartialResults) {
    const std::string out_dir = (std::filesystem::temp_directory_path() /
                                 ("tokstress_cli_abort_" + std::to_string(::getpid())))
                                    .string();
    const std::string log = temp_log_path();
    const int status = run_cli(
        "--url http://127.0.0.1:1 --model m --concurrency 8 --duration 30s --no-prewarm "
        "--abort-after 1s --no-progress --output-dir " +
            out_dir,
        log);
    EXPECT_EQ(status, 1);
    std::ifstream file(log);
    const std::string contents((std::istreambuf_iterator<char>(file)),
                               std::istreambuf_iterator<char>());
    EXPECT_NE(contents.find("error: run aborted: no token and no successful request for 1 s, and "),
              std::string::npos)
        << contents;
    EXPECT_TRUE(std::filesystem::exists(out_dir + "/summary.json"));
    std::filesystem::remove_all(out_dir);
    std::filesystem::remove(log);
}

namespace {

/// Runs the CLI (for 300 ms unless `timing` says otherwise) against a mock that answers every
/// request with HTTP `status`, and returns its exit code and output.
std::pair<int, std::string> run_against_http_error(int status,
                                                   const std::string& timing = "--duration 300ms") {
    tokstress::mock::MockConfig mock_cfg;
    mock_cfg.error_status = status;
    tokstress::mock::MockServer server(mock_cfg);
    server.start();
    const std::string out_dir = (std::filesystem::temp_directory_path() /
                                 ("tokstress_cli_http_error_" + std::to_string(::getpid())))
                                    .string();
    const std::string log = temp_log_path();
    const int exit_code =
        run_cli("--url " + server.base_url() + " --model m --concurrency 2 --no-progress " +
                    timing + " --output-dir " + out_dir,
                log);
    std::ifstream file(log);
    std::string contents((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    std::filesystem::remove_all(out_dir);
    std::filesystem::remove(log);
    return {exit_code, contents};
}

}  // namespace

TEST(CliSubprocess, EveryRequestFailingWith404PrintsTheUrlAndModelHint) {
    const auto [exit_code, output] = run_against_http_error(404);
    EXPECT_EQ(exit_code, 1);
    EXPECT_NE(output.find("tokstress: note: the server answered HTTP 404 (not found): check that "
                          "--url ends "
                          "in /v1 (e.g. http://host:8000/v1)"),
              std::string::npos)
        << output;
    EXPECT_NE(output.find("/models lists them"), std::string::npos) << output;
}

TEST(CliSubprocess, AbortingDuringWarmupOn404sPrintsTheHint) {
    // Warm-up requests are not in the statistics, but the hint counts their failures.
    const auto [exit_code, output] =
        run_against_http_error(404, "--warmup 30s --duration 1s --abort-after 1s");
    EXPECT_EQ(exit_code, 1);
    EXPECT_NE(output.find("tokstress: error: run aborted"), std::string::npos) << output;
    EXPECT_NE(output.find("tokstress: note: the server answered HTTP 404"), std::string::npos)
        << output;
}

TEST(CliSubprocess, EveryRequestFailingWithAnotherStatusPrintsNoHint) {
    const auto [exit_code, output] = run_against_http_error(500);
    EXPECT_EQ(exit_code, 1);
    EXPECT_EQ(output.find("the server answered HTTP 404"), std::string::npos) << output;
}

TEST(CliSubprocess, RealRunAgainstMockExitsZeroAndWritesOutputs) {
    tokstress::mock::MockConfig mock_cfg;
    mock_cfg.ttft = std::chrono::milliseconds(5);
    mock_cfg.output_tokens = 2;
    tokstress::mock::MockServer server(mock_cfg);
    server.start();

    const std::string out_dir = (std::filesystem::temp_directory_path() /
                                 ("tokstress_cli_out_" + std::to_string(::getpid())))
                                    .string();
    const std::string log = temp_log_path();
    const std::string args = "--url " + server.base_url() +
                             "/v1 --model m --concurrency 4 --duration 500ms --no-progress "
                             "--output-dir " +
                             out_dir;
    EXPECT_EQ(run_cli(args, log), 0);
    EXPECT_TRUE(std::filesystem::exists(out_dir + "/summary.json"));
    EXPECT_TRUE(std::filesystem::exists(out_dir + "/raw.jsonl"));
    EXPECT_TRUE(std::filesystem::exists(out_dir + "/report.csv"));

    std::filesystem::remove_all(out_dir);
    std::filesystem::remove(log);
}

TEST(CliSubprocess, ConfigFileIsOverriddenByExplicitCliFlags) {
    tokstress::mock::MockConfig mock_cfg;
    mock_cfg.ttft = std::chrono::milliseconds(5);
    mock_cfg.output_tokens = 2;
    tokstress::mock::MockServer server(mock_cfg);
    server.start();

    const std::string config_path = (std::filesystem::temp_directory_path() /
                                     ("tokstress_cli_cfg_" + std::to_string(::getpid()) + ".toml"))
                                        .string();
    {
        std::ofstream file(config_path);
        file << "model = \"from-file\"\nconcurrency = 1\n";
    }
    const std::string out_dir = (std::filesystem::temp_directory_path() /
                                 ("tokstress_cli_out2_" + std::to_string(::getpid())))
                                    .string();
    const std::string log = temp_log_path();
    const std::string args = "--config " + config_path + " --url " + server.base_url() +
                             "/v1 --model from-cli --concurrency 4 --duration 300ms "
                             "--no-progress --output-dir " +
                             out_dir;
    EXPECT_EQ(run_cli(args, log), 0);

    std::ifstream file(log);
    const std::string contents((std::istreambuf_iterator<char>(file)),
                               std::istreambuf_iterator<char>());
    EXPECT_NE(contents.find("model=from-cli"), std::string::npos)
        << "the CLI flag must win over the config file's value";

    std::filesystem::remove(config_path);
    std::filesystem::remove_all(out_dir);
    std::filesystem::remove(log);
}

TEST(CliSubprocess, WriteConfigWritesTheSettingsAndDoesNotRun) {
    const std::string config_path =
        (std::filesystem::temp_directory_path() /
         ("tokstress_cli_written_" + std::to_string(::getpid()) + ".toml"))
            .string();
    const std::string log = temp_log_path();
    // Nothing listens on port 1: a run would fail; writing the config must not start one.
    EXPECT_EQ(
        run_cli("--url http://127.0.0.1:1/v1 --concurrency 3 --write-config " + config_path, log),
        0);
    std::ifstream file(config_path);
    const std::string written((std::istreambuf_iterator<char>(file)),
                              std::istreambuf_iterator<char>());
    EXPECT_NE(written.find("\nconcurrency=3\n"), std::string::npos) << written;
    std::ifstream log_file(log);
    const std::string output((std::istreambuf_iterator<char>(log_file)),
                             std::istreambuf_iterator<char>());
    EXPECT_NE(output.find("--model must not be empty"), std::string::npos)
        << "notes what a run still needs: " << output;
    std::filesystem::remove(config_path);
    std::filesystem::remove(log);
}

TEST(CliSubprocess, ExtraBodyIsSentPrintedAndWrittenToTheSummary) {
    tokstress::mock::MockConfig mock_cfg;
    mock_cfg.ttft = std::chrono::milliseconds(5);
    mock_cfg.output_tokens = 2;
    mock_cfg.record_prompts = true;
    tokstress::mock::MockServer server(mock_cfg);
    server.start();
    const std::string out_dir = (std::filesystem::temp_directory_path() /
                                 ("tokstress_cli_extra_" + std::to_string(::getpid())))
                                    .string();
    const std::string log = temp_log_path();
    const std::string args =
        "--url " + server.base_url() +
        "/v1 --model m --concurrency 2 --duration 300ms --no-progress --output-dir " + out_dir +
        R"( --extra-body '{"chat_template_kwargs": {"enable_thinking": false}}')";
    EXPECT_EQ(run_cli(args, log), 0);

    std::ifstream file(log);
    const std::string contents((std::istreambuf_iterator<char>(file)),
                               std::istreambuf_iterator<char>());
    EXPECT_NE(contents.find(
                  R"(tokstress: extra body: {"chat_template_kwargs":{"enable_thinking":false}})"),
              std::string::npos)
        << contents;
    const auto received = server.received_requests();
    ASSERT_FALSE(received.empty());
    EXPECT_NE(received[0].body.find(R"("chat_template_kwargs":{"enable_thinking":false})"),
              std::string::npos)
        << received[0].body;
    std::ifstream summary(out_dir + "/summary.json");
    const std::string json((std::istreambuf_iterator<char>(summary)),
                           std::istreambuf_iterator<char>());
    EXPECT_NE(json.find(R"("enable_thinking": false)"), std::string::npos) << json;

    std::filesystem::remove_all(out_dir);
    std::filesystem::remove(log);
}

TEST(CliSubprocess, StartupLinesSayHowPromptsAreSizedAndWhichMaxWasRaised) {
    tokstress::mock::MockConfig mock_cfg;
    mock_cfg.ttft = std::chrono::milliseconds(5);
    mock_cfg.output_tokens = 2;
    tokstress::mock::MockServer server(mock_cfg);
    server.start();
    const std::string out_dir = (std::filesystem::temp_directory_path() /
                                 ("tokstress_cli_bounds_" + std::to_string(::getpid())))
                                    .string();
    const std::string log = temp_log_path();
    EXPECT_EQ(run_cli("--url " + server.base_url() +
                          "/v1 --model m --concurrency 1 --duration 300ms --no-progress "
                          "--input-mean 5000 --output-dir " +
                          out_dir,
                      log),
              0);
    std::ifstream file(log);
    const std::string contents((std::istreambuf_iterator<char>(file)),
                               std::istreambuf_iterator<char>());
    EXPECT_NE(contents.find("tokstress: note: prompts are sized at ~4 characters per token; the "
                            "summary's \"input mean\" is the server's count"),
              std::string::npos)
        << contents;
    EXPECT_NE(contents.find(
                  "tokstress: note: --input-max raised from 4096 to 5000 to fit --input-mean\n"),
              std::string::npos)
        << contents;
    std::ifstream config(out_dir + "/config.toml");
    const std::string written((std::istreambuf_iterator<char>(config)),
                              std::istreambuf_iterator<char>());
    EXPECT_NE(written.find("\ninput-max=5000\n"), std::string::npos) << "the run as it ran";
    std::filesystem::remove_all(out_dir);
    std::filesystem::remove(log);
}

TEST(CliSubprocess, AWrittenTemplateWithARaisedMeanRuns) {
    tokstress::mock::MockConfig mock_cfg;
    mock_cfg.ttft = std::chrono::milliseconds(5);
    mock_cfg.output_tokens = 2;
    tokstress::mock::MockServer server(mock_cfg);
    server.start();
    const auto tmp = std::filesystem::temp_directory_path();
    const std::string pid = std::to_string(::getpid());
    const std::string written = (tmp / ("tokstress_cli_template_" + pid + ".toml")).string();
    const std::string out_dir = (tmp / ("tokstress_cli_template_" + pid)).string();
    const std::string log = temp_log_path();
    ASSERT_EQ(run_cli("--url " + server.base_url() +
                          "/v1 --model m --concurrency 1 --duration 300ms --no-progress "
                          "--output-dir " +
                          out_dir + " --write-config " + written,
                      log),
              0);
    std::string text;
    {
        std::ifstream file(written);
        text.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    }
    EXPECT_NE(text.find("\n# input-max=4096 (leave out"), std::string::npos) << text;
    const auto at = text.find("\ninput-mean=128\n");
    ASSERT_NE(at, std::string::npos) << text;
    text.replace(at, std::string("\ninput-mean=128\n").size(), "\ninput-mean=5000\n");
    std::ofstream(written) << text;

    EXPECT_EQ(run_cli("--config " + written, log), 0);
    std::ifstream log_file(log);
    const std::string output((std::istreambuf_iterator<char>(log_file)),
                             std::istreambuf_iterator<char>());
    EXPECT_NE(output.find("--input-max raised from 4096 to 5000 to fit --input-mean"),
              std::string::npos)
        << output;
    std::ifstream config(out_dir + "/config.toml");
    const std::string recorded((std::istreambuf_iterator<char>(config)),
                               std::istreambuf_iterator<char>());
    EXPECT_NE(recorded.find("\ninput-max=5000\n"), std::string::npos)
        << "the run's own config.toml records the value it ran with";
    std::filesystem::remove(written);
    std::filesystem::remove_all(out_dir);
    std::filesystem::remove(log);
}

TEST(CliSubprocess, AGivenMaxBelowTheMeanOrMinAboveItExitsTwo) {
    const std::string log = temp_log_path();
    for (const auto& [flags, message] : std::vector<std::pair<std::string, std::string>>{
             {"--input-mean 16384 --input-max 4096",
              "--input-mean (16384) is above --input-max (4096): raise --input-max or lower "
              "--input-mean"},
             {"--output-mean 8 --output-min 64",
              "--output-mean (8) is below --output-min (64): lower --output-min or raise "
              "--output-mean"}}) {
        EXPECT_EQ(run_cli("--url http://localhost:1 --model m " + flags, log), 2) << flags;
        std::ifstream file(log);
        const std::string contents((std::istreambuf_iterator<char>(file)),
                                   std::istreambuf_iterator<char>());
        EXPECT_NE(contents.find(message), std::string::npos) << contents;
    }
    std::filesystem::remove(log);
}

TEST(CliSubprocess, InvalidExtraBodyFailsValidationWithExitTwo) {
    const std::string log = temp_log_path();
    EXPECT_EQ(
        run_cli(R"(--url http://localhost:1 --model m --extra-body '{"stream": false}')", log), 2);
    std::ifstream file(log);
    const std::string contents((std::istreambuf_iterator<char>(file)),
                               std::istreambuf_iterator<char>());
    EXPECT_NE(contents.find("--extra-body: sets stream, which tokstress sets itself"),
              std::string::npos)
        << contents;
    std::filesystem::remove(log);
}

TEST(CliSubprocess, BadFlagsAndConfigFilesExitTwo) {
    const std::string log = temp_log_path();
    EXPECT_EQ(run_cli("--model m --duration soon", log), 2);
    EXPECT_EQ(run_cli("--model m --no-such-flag", log), 2);
    EXPECT_EQ(run_cli("--model m --config /no/such/tokstress.toml", log), 2);
    std::filesystem::remove(log);
}

TEST(CliSubprocess, TheRunsConfigIsWrittenAndTheApiKeyIsInNoConfigFile) {
    tokstress::mock::MockConfig mock_cfg;
    mock_cfg.ttft = std::chrono::milliseconds(5);
    mock_cfg.output_tokens = 2;
    tokstress::mock::MockServer server(mock_cfg);
    server.start();
    const auto dir = std::filesystem::temp_directory_path() /
                     ("tokstress_cli_key_" + std::to_string(::getpid()));
    const std::string out_dir = (dir / "out").string();
    const std::string written = (dir / "written.toml").string();
    std::filesystem::create_directories(dir);
    const std::string log = temp_log_path();
    const std::string key = "TOKSTRESS_API_KEY=sk-secret-key-in-the-env";  // gitleaks:allow
    const std::string args = "--url " + server.base_url() +
                             "/v1 --model m --concurrency 2 --duration 300ms --no-progress "
                             "--output-dir " +
                             out_dir;
    EXPECT_EQ(run_cli(args, log, key), 0);
    EXPECT_EQ(run_cli(args + " --write-config " + written, log, key), 0);

    const auto read = [](const std::string& path) {
        std::ifstream file(path);
        return std::string((std::istreambuf_iterator<char>(file)),
                           std::istreambuf_iterator<char>());
    };
    const std::string run_config = read(out_dir + "/config.toml");
    EXPECT_NE(run_config.find("\nconcurrency=2\n"), std::string::npos) << run_config;
    EXPECT_EQ(run_config.find("\nseed=\"\""), std::string::npos)
        << "the run's seed, random or not, is written: " << run_config;
    for (const auto& text : {run_config, read(written)}) {
        ASSERT_FALSE(text.empty());
        EXPECT_EQ(text.find("sk-secret-key-in-the-env"), std::string::npos) << text;
    }
    std::filesystem::remove_all(dir);
    std::filesystem::remove(log);
}

TEST(CliSubprocess, SweepWritesEveryStepAndTheSweepFilesAndExitsZero) {
    tokstress::mock::MockConfig mock_cfg;
    mock_cfg.ttft = std::chrono::milliseconds(5);
    mock_cfg.output_tokens = 2;
    tokstress::mock::MockServer server(mock_cfg);
    server.start();

    const std::string out_dir = (std::filesystem::temp_directory_path() /
                                 ("tokstress_cli_sweep_" + std::to_string(::getpid())))
                                    .string();
    std::filesystem::remove_all(out_dir);
    const std::string log = temp_log_path();
    const std::string args = "--url " + server.base_url() +
                             "/v1 --model m --sweep 1,2 --slo-ttft 1s --duration 300ms "
                             "--no-progress --output-dir " +
                             out_dir;
    EXPECT_EQ(run_cli(args, log), 0);
    for (const char* file : {"config.toml", "sweep.json", "sweep.csv", "step-01-c1/summary.json",
                             "step-01-c1/config.toml", "step-02-c2/raw.jsonl"}) {
        EXPECT_TRUE(std::filesystem::exists(out_dir + "/" + file)) << file;
    }
    std::ifstream log_file(log);
    const std::string output((std::istreambuf_iterator<char>(log_file)),
                             std::istreambuf_iterator<char>());
    EXPECT_NE(output.find("sweep [2/2] concurrency 2:"), std::string::npos) << output;
    EXPECT_NE(output.find("no knee found: every level met the SLO (highest tested: 2)"),
              std::string::npos)
        << output;
    EXPECT_EQ(output.find("=== tokstress summary ==="), std::string::npos)
        << "a sweep prints its own table, not each step's";

    std::filesystem::remove_all(out_dir);
    std::filesystem::remove(log);
}

TEST(CliSubprocess, SweepThatCannotStartExitsOneAndStillWritesSweepJson) {
    const std::string out_dir = (std::filesystem::temp_directory_path() /
                                 ("tokstress_cli_sweep_fail_" + std::to_string(::getpid())))
                                    .string();
    std::filesystem::remove_all(out_dir);
    const std::string log = temp_log_path();
    EXPECT_EQ(run_cli("--url http://127.0.0.1:1/v1 --model m --sweep 1,2 --duration 300ms "
                      "--connect-timeout 1s --no-progress --output-dir " +
                          out_dir,
                      log),
              1);
    std::ifstream sweep(out_dir + "/sweep.json");
    const std::string json((std::istreambuf_iterator<char>(sweep)),
                           std::istreambuf_iterator<char>());
    EXPECT_NE(json.find("\"stop_reason\": \"startup_failed\""), std::string::npos) << json;

    std::filesystem::remove_all(out_dir);
    std::filesystem::remove(log);
}

TEST(CliSubprocess, InvalidSweepFailsValidationWithExitTwo) {
    const std::string log = temp_log_path();
    EXPECT_EQ(run_cli("--url http://localhost:1 --model m --sweep 16,4", log), 2);
    std::filesystem::remove(log);
}

// --- report.html ---------------------------------------------------------------------------------

namespace {

std::string read_file(const std::string& path) {
    std::ifstream file(path);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

/// The last non-empty line of `text`.
std::string last_line(const std::string& text) {
    const auto end = text.find_last_not_of('\n');
    if (end == std::string::npos) {
        return {};
    }
    const auto start = text.rfind('\n', end);
    return text.substr(start == std::string::npos ? 0 : start + 1,
                       end - (start == std::string::npos ? 0 : start + 1) + 1);
}

std::size_t count_of(const std::string& text, const std::string& what) {
    std::size_t n = 0;
    for (auto at = text.find(what); at != std::string::npos; at = text.find(what, at + 1)) {
        ++n;
    }
    return n;
}

/// A copy of a fixture results directory (tests/fixtures/report_dirs) to run the command on.
std::string fs_copy_fixture(const std::string& name) {
    const auto to = std::filesystem::temp_directory_path() /
                    ("tokstress_cli_fixture_" + std::to_string(::getpid()));
    std::filesystem::remove_all(to);
    std::filesystem::copy(std::filesystem::path(TOKSTRESS_FIXTURES_DIR) / "report_dirs" / name, to,
                          std::filesystem::copy_options::recursive);
    return to.string();
}

std::string temp_dir(const std::string& name) {
    const auto dir = std::filesystem::temp_directory_path() /
                     ("tokstress_cli_" + name + "_" + std::to_string(::getpid()));
    std::filesystem::remove_all(dir);
    return dir.string();
}

struct CliRun {
    int exit_code = 0;
    std::string output;
};

/// A short run against a mock, with `extra` arguments, writing to `out_dir`.
CliRun short_run(const std::string& out_dir, const std::string& extra) {
    tokstress::mock::MockConfig mock_cfg;
    mock_cfg.ttft = std::chrono::milliseconds(5);
    mock_cfg.output_tokens = 2;
    tokstress::mock::MockServer server(mock_cfg);
    server.start();
    const std::string log = temp_log_path();
    CliRun run;
    run.exit_code =
        run_cli("--url " + server.base_url() +
                    "/v1 --model m --concurrency 2 --duration 300ms --no-progress --output-dir " +
                    out_dir + " " + extra,
                log);
    run.output = read_file(log);
    std::filesystem::remove(log);
    return run;
}

}  // namespace

TEST(CliSubprocess, TheReportIsWrittenAndItsPathIsTheLastLine) {
    const std::string out_dir = temp_dir("report");
    const auto run = short_run(out_dir, "");
    EXPECT_EQ(run.exit_code, 0);
    EXPECT_EQ(last_line(run.output), "report: " + out_dir + "/report.html") << run.output;
    EXPECT_NE(read_file(out_dir + "/report.html").find("id=\"tokstress-data\""), std::string::npos);
    EXPECT_FALSE(std::filesystem::exists(out_dir + "/report.html.tmp"));
    std::filesystem::remove_all(out_dir);
}

TEST(CliSubprocess, NoHtmlAndItsConfigKeyWriteNoReport) {
    const std::string out_dir = temp_dir("no_html");
    const auto flag = short_run(out_dir, "--no-html");
    EXPECT_EQ(flag.exit_code, 0);
    EXPECT_FALSE(std::filesystem::exists(out_dir + "/report.html"));
    EXPECT_EQ(flag.output.find("report:"), std::string::npos) << flag.output;
    EXPECT_NE(read_file(out_dir + "/config.toml").find("\nhtml=false\n"), std::string::npos)
        << "the run's config.toml repeats it";

    // The same through a config file: `html = false`.
    const std::string config = out_dir + ".toml";
    std::ofstream(config) << "html = false\n";
    std::filesystem::remove_all(out_dir);
    const auto key = short_run(out_dir, "--config " + config);
    EXPECT_EQ(key.exit_code, 0) << key.output;
    EXPECT_FALSE(std::filesystem::exists(out_dir + "/report.html"));
    std::filesystem::remove_all(out_dir);
    std::filesystem::remove(config);
}

TEST(CliSubprocess, AReportThatCannotBeWrittenWarnsOnceAndChangesNothingElse) {
    // report.html is a directory, so the page cannot be written; everything else can.
    for (const bool abort : {false, true}) {
        const std::string control = temp_dir(abort ? "control_abort" : "control");
        const std::string blocked = temp_dir(abort ? "blocked_abort" : "blocked");
        std::filesystem::create_directories(blocked + "/report.html");
        const std::string args =
            abort ? "--url http://127.0.0.1:1 --model m --concurrency 8 --duration 30s "
                    "--no-prewarm --abort-after 1s --no-progress --output-dir "
                  : "";
        CliRun expected;
        CliRun got;
        if (abort) {
            const std::string log = temp_log_path();
            expected.exit_code = run_cli(args + control, log);
            got.exit_code = run_cli(args + blocked, log);
            got.output = read_file(log);
            std::filesystem::remove(log);
        } else {
            expected = short_run(control, "");
            got = short_run(blocked, "");
        }
        SCOPED_TRACE(abort ? "an aborted run" : "a run");
        EXPECT_EQ(got.exit_code, expected.exit_code);
        EXPECT_EQ(got.exit_code, abort ? 1 : 0);
        EXPECT_EQ(count_of(got.output, "report.html not written"), 1U) << got.output;
        EXPECT_EQ(got.output.find("report: "), std::string::npos) << got.output;
        for (const char* file : {"summary.json", "raw.jsonl", "report.csv", "config.toml"}) {
            EXPECT_TRUE(std::filesystem::exists(blocked + "/" + file)) << file;
        }
        const auto doc = nlohmann::json::parse(read_file(blocked + "/summary.json"));
        const auto reference = nlohmann::json::parse(read_file(control + "/summary.json"));
        std::vector<std::string> keys;
        std::vector<std::string> reference_keys;
        for (const auto& [key, value] : doc.items()) {
            keys.push_back(key);
        }
        for (const auto& [key, value] : reference.items()) {
            reference_keys.push_back(key);
        }
        EXPECT_EQ(keys, reference_keys) << "the same summary.json, written in full";
        EXPECT_GT(doc["total_requests"].get<int>(), 0);
        EXPECT_FALSE(std::filesystem::exists(blocked + "/report.html.tmp")) << "nothing left over";
        std::filesystem::remove_all(control);
        std::filesystem::remove_all(blocked);
    }
}

TEST(CliSubprocess, ASweepWritesEveryLevelsPageAndItsOwnLinkedBothWays) {
    tokstress::mock::MockConfig mock_cfg;
    mock_cfg.ttft = std::chrono::milliseconds(5);
    mock_cfg.output_tokens = 2;
    tokstress::mock::MockServer server(mock_cfg);
    server.start();
    const std::string out_dir = temp_dir("sweep_report");
    const std::string log = temp_log_path();
    EXPECT_EQ(run_cli("--url " + server.base_url() +
                          "/v1 --model m --sweep 1,2 --slo-ttft 1s --duration 300ms "
                          "--no-progress --output-dir " +
                          out_dir,
                      log),
              0);
    const std::string output = read_file(log);
    EXPECT_EQ(last_line(output), "report: " + out_dir + "/report.html (and one per level)")
        << output;
    const std::string sweep_page = read_file(out_dir + "/report.html");
    for (const char* level : {"step-01-c1", "step-02-c2"}) {
        EXPECT_NE(sweep_page.find(std::string(level) + "/report.html"), std::string::npos) << level;
        const std::string page = read_file(out_dir + "/" + level + "/report.html");
        EXPECT_NE(page.find("\"sweep_page\":\"../report.html\""), std::string::npos) << level;
    }
    EXPECT_NE(sweep_page.find("\"complete\":true"), std::string::npos);
    EXPECT_EQ(count_of(output, "report: "), 1U) << "one line for all the sweep's pages";
    std::filesystem::remove_all(out_dir);
    std::filesystem::remove(log);
}

TEST(CliSubprocess, ASweepsPageThatCannotBeWrittenWarnsOnce) {
    tokstress::mock::MockConfig mock_cfg;
    mock_cfg.ttft = std::chrono::milliseconds(5);
    mock_cfg.output_tokens = 2;
    tokstress::mock::MockServer server(mock_cfg);
    server.start();
    const std::string out_dir = temp_dir("sweep_blocked");
    std::filesystem::create_directories(out_dir + "/report.html");
    const std::string log = temp_log_path();
    EXPECT_EQ(run_cli("--url " + server.base_url() +
                          "/v1 --model m --sweep 1,2,3 --slo-ttft 1s --duration 200ms "
                          "--no-progress --output-dir " +
                          out_dir,
                      log),
              0);
    const std::string output = read_file(log);
    EXPECT_EQ(count_of(output, "report.html not written"), 1U)
        << "tried after each level and at the end, reported once: " << output;
    EXPECT_TRUE(std::filesystem::exists(out_dir + "/sweep.json"));
    EXPECT_TRUE(std::filesystem::exists(out_dir + "/step-03-c3/report.html"));
    std::filesystem::remove_all(out_dir);
    std::filesystem::remove(log);
}

TEST(CliSubprocess, AnInterruptedSweepStillHasItsPage) {
    tokstress::mock::MockConfig mock_cfg;
    mock_cfg.ttft = std::chrono::milliseconds(5);
    mock_cfg.output_tokens = 2;
    tokstress::mock::MockServer server(mock_cfg);
    server.start();
    const std::string out_dir = temp_dir("sweep_killed");
    const std::string log = temp_log_path();
    const std::string pid_file = out_dir + ".pid";
    // Level 2 runs for a minute; the sweep is killed once level 1's page and the sweep's are there.
    std::thread sweep([&] {
        const std::string command =
            "\"" + std::string(TOKSTRESS_CLI_PATH) + "\" --url " + server.base_url() +
            "/v1 --model m --sweep 1,2 --duration 1s --no-progress "
            "--output-dir " +
            out_dir + " > \"" + log + "\" 2>&1 & echo $! > \"" + pid_file + "\"; wait";
        std::system(command.c_str());
    });
    std::string page;
    for (int i = 0; i < 300 && page.empty(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        page = read_file(out_dir + "/report.html");
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(300));  // into level 2
    ::kill(static_cast<pid_t>(std::stoi(read_file(pid_file))), SIGKILL);
    sweep.join();
    ASSERT_FALSE(page.empty()) << read_file(log);
    EXPECT_NE(page.find("sweep incomplete: 1 of 2 levels run"), std::string::npos);
    EXPECT_TRUE(std::filesystem::exists(out_dir + "/step-01-c1/report.html"));
    EXPECT_FALSE(std::filesystem::exists(out_dir + "/step-02-c2/report.html"))
        << "killed during level 2";
    std::filesystem::remove_all(out_dir);
    std::filesystem::remove(log);
    std::filesystem::remove(pid_file);
}

TEST(CliSubprocess, TheReportSubcommandRunsFromTheBinary) {
    const auto dir = fs_copy_fixture("run");
    const std::string log = temp_log_path();
    EXPECT_EQ(run_cli("report " + dir, log), 0);
    EXPECT_EQ(read_file(log), "report: " + dir + "/report.html\n");
    EXPECT_EQ(run_cli("report " + dir + " --url http://x/v1", log), 2) << "no run options after it";
    std::filesystem::remove_all(dir);
    std::filesystem::remove(log);
}

TEST(CliSubprocess, TheSameFilesGiveTheSamePagesButForTheirTime) {
    // Spec 3.8: two separate processes build every page from the same files; the pages are
    // byte-identical once the one timestamp, which appears once in each, is taken out.
    const std::string log = temp_log_path();
    for (const char* fixture : {"run", "run_v0.4", "sweep"}) {
        const auto dir = fs_copy_fixture(fixture);
        std::vector<std::string> pages;
        for (const auto& entry : std::filesystem::recursive_directory_iterator(dir)) {
            if (entry.path().filename() == "summary.json" ||
                entry.path().filename() == "sweep.json") {
                pages.push_back((entry.path().parent_path() / "report.html").string());
            }
        }
        std::vector<std::string> first;
        ASSERT_EQ(run_cli("report " + dir, log), 0) << fixture;
        for (const auto& page : pages) {
            first.push_back(read_file(page));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1100));  // a different timestamp
        ASSERT_EQ(run_cli("report " + dir, log), 0) << fixture;
        for (std::size_t i = 0; i < pages.size(); ++i) {
            std::string a = first[i];
            std::string b = read_file(pages[i]);
            ASSERT_FALSE(a.empty()) << pages[i];
            EXPECT_NE(a, b) << pages[i] << ": the timestamps differ";
            for (std::string* html : {&a, &b}) {
                const std::string key = "\"generated_at\":\"";
                const auto at = html->find(key);
                ASSERT_NE(at, std::string::npos) << pages[i];
                const auto end = html->find('"', at + key.size());
                const std::string stamp = html->substr(at + key.size(), end - at - key.size());
                EXPECT_EQ(stamp.size(), 20U) << stamp;
                EXPECT_EQ(html->find(stamp, end), std::string::npos) << "only once: " << pages[i];
                html->replace(at + key.size(), stamp.size(), "TIME");
            }
            EXPECT_EQ(a, b) << pages[i];
        }
        std::filesystem::remove_all(dir);
    }
    std::filesystem::remove(log);
}

// Everything on stderr is an error, a warning or a note, each with its prefix, from `tokstress`
// and from `tokstress report` alike; exit codes stay 2 for usage errors and 1 for failures.
TEST(CliSubprocess, StderrHasThreeLevelsErrorWarningAndNote) {
    const std::string log = temp_log_path();
    const auto output = [&log] {
        std::ifstream file(log);
        return std::string((std::istreambuf_iterator<char>(file)),
                           std::istreambuf_iterator<char>());
    };
    const auto tmp = std::filesystem::temp_directory_path();
    const std::string pid = std::to_string(::getpid());

    // Errors: a bad flag, a missing config file, an invalid configuration.
    EXPECT_EQ(run_cli("--url http://localhost:1 --model m --bogus", log), 2);
    EXPECT_EQ(output(),
              "tokstress: error: The following argument was not expected: --bogus\n"
              "Run with --help for more information.\n");
    const std::string missing = (tmp / ("tokstress_cli_missing_" + pid + ".toml")).string();
    EXPECT_EQ(run_cli("--config " + missing, log), 2);
    EXPECT_EQ(output(),
              "tokstress: error: " + missing +
                  " was not readable (missing?)\nRun with --help for more information.\n");
    EXPECT_EQ(run_cli("--url http://localhost:1", log), 2);
    EXPECT_EQ(output().rfind("tokstress: error: invalid configuration:\n  - ", 0), 0) << output();

    // `tokstress report`: a usage error and a failure.
    EXPECT_EQ(run_cli("report", log), 2);
    EXPECT_EQ(output(),
              "tokstress: error: results-dir is required\n"
              "Run with --help for more information.\n");
    const std::string no_dir = (tmp / ("tokstress_cli_no_dir_" + pid)).string();
    EXPECT_EQ(run_cli("report " + no_dir, log), 1);
    EXPECT_EQ(output(), "tokstress: error: " + no_dir + " is not a directory\n");

    // A warning and notes: a written config that a run would reject, with a raised max.
    const std::string written = (tmp / ("tokstress_cli_levels_" + pid + ".toml")).string();
    EXPECT_EQ(run_cli("--url http://localhost:1 --input-mean 5000 --write-config " + written, log),
              0);
    const std::string levels = output();
    EXPECT_NE(levels.find("tokstress: note: --input-max raised from 4096 to 5000 to fit "
                          "--input-mean\n"),
              std::string::npos)
        << levels;
    EXPECT_NE(levels.find("tokstress: note: wrote the configuration to " + written + "\n"),
              std::string::npos)
        << levels;
    EXPECT_NE(
        levels.find("tokstress: warning: a run needs this fixed: --model must not be empty\n"),
        std::string::npos)
        << levels;
    std::istringstream lines(levels);
    for (std::string line; std::getline(lines, line);) {
        EXPECT_TRUE(line.starts_with("tokstress: error: ") ||
                    line.starts_with("tokstress: warning: ") ||
                    line.starts_with("tokstress: note: "))
            << line;
    }
    std::filesystem::remove(written);
    std::filesystem::remove(log);
}

// Lengths above 2^24 tokens are a usage error before anything starts, from a flag or a config file,
// and the extreme values that used to hang or use gigabytes stop at once.
TEST(CliSubprocess, LengthsAboveTheLimitExitTwoAtOnce) {
    const std::string log = temp_log_path();
    const auto output = [&log] {
        std::ifstream file(log);
        return std::string((std::istreambuf_iterator<char>(file)),
                           std::istreambuf_iterator<char>());
    };
    const std::string run = "--url http://localhost:1 --model m --duration 1s --no-progress ";
    for (const std::string mean : {"100000000", "4294967295", "4294967296", "1e300"}) {
        EXPECT_EQ(run_cli_within(20, run + "--input-mean " + mean, log), 2) << mean;
        EXPECT_NE(output().find("tokstress: error: invalid configuration:\n  - --input-mean"),
                  std::string::npos)
            << output();
        EXPECT_NE(output().find("is above the 16777216-token limit: lower --input-mean"),
                  std::string::npos)
            << output();
    }
    const std::string config = temp_log_path() + ".toml";
    {
        std::ofstream file(config);
        file << "url = \"http://localhost:1\"\nmodel = \"m\"\nprefix-groups = 2\n"
                "prefix-tokens = 20000000\n";
    }
    EXPECT_EQ(run_cli_within(20, "--config " + config, log), 2);
    EXPECT_NE(output().find("--prefix-tokens (20000000) is above the 16777216-token limit"),
              std::string::npos)
        << "from a config file: " << output();
    std::filesystem::remove(config);
    std::filesystem::remove(log);
}

// Prompts that cannot fit in any machine's memory: a usage error before connecting.
TEST(CliSubprocess, PromptsBeyondMemoryExitTwoBeforeConnecting) {
    if (!tokstress::engine::physical_memory_bytes()) {
        GTEST_SKIP() << "the memory size cannot be read here";
    }
    const std::string log = temp_log_path();
    // 10 million requests of 16 million tokens in flight: about a petabyte.
    EXPECT_EQ(run_cli_within(20,
                             "--url http://localhost:1 --model m --duration 1s --no-progress "
                             "--input-mean 16000000 --concurrency 10000000",
                             log),
              2);
    std::ifstream file(log);
    const std::string contents((std::istreambuf_iterator<char>(file)),
                               std::istreambuf_iterator<char>());
    EXPECT_EQ(contents.rfind("tokstress: error: prompts would need at least about ", 0), 0U)
        << contents;
    EXPECT_NE(contents.find("lower --input-mean/--input-spread, --concurrency or --workers\n"),
              std::string::npos)
        << contents;
    EXPECT_EQ(contents.find("cannot connect"), std::string::npos) << "nothing was started";
    std::filesystem::remove(log);
}

namespace {

std::string read_file(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

/// Every file under `dir` (if it exists) that contains `secret`.
std::vector<std::string> files_containing(const std::filesystem::path& dir,
                                          const std::string& secret) {
    std::vector<std::string> found;
    if (!std::filesystem::exists(dir)) {
        return found;
    }
    for (const auto& entry : std::filesystem::recursive_directory_iterator(dir)) {
        if (entry.is_regular_file() && read_file(entry.path()).find(secret) != std::string::npos) {
            found.push_back(entry.path().string());
        }
    }
    return found;
}

}  // namespace

TEST(CliSubprocess, APasswordInTheUrlIsNeverPrintedOrWritten) {
    const std::string secret = "s3cret";
    const std::string url = "http://user:" + secret + "@localhost:8000/v1";
    const auto dir = std::filesystem::temp_directory_path() /
                     ("tokstress_cred_test_" + std::to_string(::getpid()));
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const std::string log = (dir / "cli.log").string();
    const auto out = dir / "out";
    const auto written = dir / "written.toml";
    const auto given = dir / "given.toml";
    {
        std::ofstream file(given);
        file << "url = \"" << url << "\"\nmodel = \"m\"\n";
    }
    struct Case {
        std::string name;
        std::string args;
    };
    const std::vector<Case> cases{
        {"--write-config", "--url " + url + " --model m --write-config " + written.string()},
        {"a run", "--url " + url + " --model m --output-dir " + out.string()},
        {"a URL without --url", url + " --model m --output-dir " + out.string()},
        {"--config", "--config " + given.string() + " --output-dir " + out.string()},
        {"--config with --write-config",
         "--config " + given.string() + " --write-config " + written.string()},
    };
    for (const auto& c : cases) {
        SCOPED_TRACE(c.name);
        EXPECT_EQ(run_cli(c.args, log), 2);
        const std::string printed = read_file(log);
        EXPECT_EQ(printed.find(secret), std::string::npos) << printed;
        EXPECT_NE(printed.find("***@localhost"), std::string::npos) << printed;
        EXPECT_FALSE(std::filesystem::exists(written)) << "nothing written";
        EXPECT_EQ(files_containing(out, secret), std::vector<std::string>{});
    }
    std::filesystem::remove_all(dir);
}

TEST(CliSubprocess, ARedirectingServerGetsTheRedirectHintEverywhere) {
    tokstress::mock::MockConfig mock_cfg;
    mock_cfg.raw_response =
        "HTTP/1.1 301 Moved Permanently\r\n"
        "Location: https://api.example.invalid/v1/chat/completions\r\n"
        "Content-Length: 0\r\n\r\n";
    tokstress::mock::MockServer server(mock_cfg);
    server.start();
    const auto dir = std::filesystem::temp_directory_path() /
                     ("tokstress_cli_redirect_" + std::to_string(::getpid()));
    std::filesystem::remove_all(dir);
    const std::string log = temp_log_path();
    const std::string hint =
        "the server redirected to https://api.example.invalid/v1/chat/completions: use --url "
        "https://api.example.invalid/v1";

    // The run: every request an http_error, and the hint on stderr.
    EXPECT_EQ(run_cli("--url " + server.base_url() +
                          "/v1 --model m --concurrency 2 --no-progress --duration 300ms "
                          "--output-dir " +
                          dir.string(),
                      log),
              1);
    const std::string output = read_file(log);
    EXPECT_NE(output.find("http_error"), std::string::npos) << output;
    EXPECT_EQ(output.find("empty_response"), std::string::npos) << output;
    EXPECT_NE(output.find("tokstress: note: " + hint), std::string::npos) << output;

    // summary.json keeps the location, in schema 8.
    const auto summary = nlohmann::json::parse(read_file(dir / "summary.json"));
    EXPECT_EQ(summary["schema_version"], 8);
    EXPECT_EQ(summary["redirect_location"], "https://api.example.invalid/v1/chat/completions");

    // `tokstress report` builds the page again from it, hint included.
    std::filesystem::remove(dir / "report.html");
    EXPECT_EQ(run_cli("report " + dir.string(), log), 0) << read_file(log);
    EXPECT_NE(read_file(dir / "report.html").find(hint), std::string::npos);

    std::filesystem::remove_all(dir);
    std::filesystem::remove(log);
}
