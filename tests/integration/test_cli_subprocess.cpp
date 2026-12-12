#include <gtest/gtest.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <utility>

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
    EXPECT_NE(output.find("hint: the server answered HTTP 404 (not found): check that --url ends "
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
    EXPECT_NE(output.find("error: run aborted"), std::string::npos) << output;
    EXPECT_NE(output.find("hint: the server answered HTTP 404"), std::string::npos) << output;
}

TEST(CliSubprocess, EveryRequestFailingWithAnotherStatusPrintsNoHint) {
    const auto [exit_code, output] = run_against_http_error(500);
    EXPECT_EQ(exit_code, 1);
    EXPECT_EQ(output.find("hint:"), std::string::npos) << output;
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
    const std::string key = "TOKSTRESS_API_KEY=sk-secret-key-in-the-env";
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
