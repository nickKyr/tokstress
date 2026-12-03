#include <gtest/gtest.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

#include "tokstress/mock/mock_server.hpp"

// Exercises src/main.cpp itself (the only file not reachable through the library's own API) by
// running the actual compiled CLI binary as a subprocess - CLAUDE.md rule 2 ("every public
// function gets unit tests") read down to the entry point. TOKSTRESS_CLI_PATH is injected by
// tests/CMakeLists.txt from the real build, so this always runs the binary this build just
// produced, not a stale one.

namespace {

[[nodiscard]] int run_cli(const std::string& args, const std::string& log_path) {
    const std::string command =
        std::string("\"") + TOKSTRESS_CLI_PATH + "\" " + args + " > \"" + log_path + "\" 2>&1";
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

TEST(CliSubprocess, VersionExitsZero) {
    const std::string log = temp_log_path();
    EXPECT_EQ(run_cli("--version", log), 0);
    std::filesystem::remove(log);
}

TEST(CliSubprocess, MissingModelFailsValidationWithExitOne) {
    const std::string log = temp_log_path();
    EXPECT_EQ(run_cli("--url http://localhost:1", log), 1);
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

TEST(CliSubprocess, MaxConsecutiveErrorsExitsOneWithAClearErrorAndPartialResults) {
    const std::string out_dir = (std::filesystem::temp_directory_path() /
                                 ("tokstress_cli_abort_" + std::to_string(::getpid())))
                                    .string();
    const std::string log = temp_log_path();
    const int status = run_cli(
        "--url http://127.0.0.1:1 --model m --concurrency 2 --duration 30s --no-prewarm "
        "--max-consecutive-errors 3 --no-progress --output-dir " +
            out_dir,
        log);
    EXPECT_EQ(status, 1);
    std::ifstream file(log);
    const std::string contents((std::istreambuf_iterator<char>(file)),
                               std::istreambuf_iterator<char>());
    EXPECT_NE(contents.find("error: run aborted: 3 consecutive errors (last: connect_failed"),
              std::string::npos)
        << contents;
    EXPECT_TRUE(std::filesystem::exists(out_dir + "/summary.json"));
    std::filesystem::remove_all(out_dir);
    std::filesystem::remove(log);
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

TEST(CliSubprocess, YamlConfigIsOverriddenByExplicitCliFlags) {
    tokstress::mock::MockConfig mock_cfg;
    mock_cfg.ttft = std::chrono::milliseconds(5);
    mock_cfg.output_tokens = 2;
    tokstress::mock::MockServer server(mock_cfg);
    server.start();

    const std::string yaml_path = (std::filesystem::temp_directory_path() /
                                   ("tokstress_cli_cfg_" + std::to_string(::getpid()) + ".yaml"))
                                      .string();
    {
        std::ofstream yaml(yaml_path);
        yaml << "model: from-yaml\nconcurrency: 1\n";
    }
    const std::string out_dir = (std::filesystem::temp_directory_path() /
                                 ("tokstress_cli_out2_" + std::to_string(::getpid())))
                                    .string();
    const std::string log = temp_log_path();
    const std::string args = "--config " + yaml_path + " --url " + server.base_url() +
                             "/v1 --model from-cli --concurrency 4 --duration 300ms "
                             "--no-progress --output-dir " +
                             out_dir;
    EXPECT_EQ(run_cli(args, log), 0);

    std::ifstream file(log);
    const std::string contents((std::istreambuf_iterator<char>(file)),
                               std::istreambuf_iterator<char>());
    EXPECT_NE(contents.find("model=from-cli"), std::string::npos)
        << "the CLI flag must win over the YAML file's value";

    std::filesystem::remove(yaml_path);
    std::filesystem::remove_all(out_dir);
    std::filesystem::remove(log);
}
