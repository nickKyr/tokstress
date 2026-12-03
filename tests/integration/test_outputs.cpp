#include <gtest/gtest.h>
#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>

#include "test_helpers.hpp"
#include "tokstress/engine/engine.hpp"
#include "tokstress/report/csv_reporter.hpp"
#include "tokstress/report/json_summary_reporter.hpp"
#include "tokstress/report/jsonl_raw_reporter.hpp"
#include "tokstress/report/multi_reporter.hpp"

using namespace tokstress;

// Acceptance criterion: "summary.json, raw.jsonl and report.csv are written ... and agree with
// the returned RunSummary."
TEST(OutputsIntegration, AllThreeFilesExistParseAndAgreeWithReturnedSummary) {
    mock::MockConfig mock_cfg;
    mock_cfg.ttft = std::chrono::milliseconds(10);
    mock_cfg.output_tokens = 4;
    mock::MockServer server(mock_cfg);
    server.start();

    const std::string dir = (std::filesystem::temp_directory_path() /
                             ("tokstress_outputs_test_" + std::to_string(::getpid())))
                                .string();

    RunConfig cfg = test::config_for(server);
    cfg.duration = std::chrono::milliseconds(500);
    cfg.output_dir = dir;

    report::MultiReporter reporter;
    reporter.add(std::make_unique<report::JsonSummaryReporter>());
    reporter.add(std::make_unique<report::JsonlRawReporter>());
    reporter.add(std::make_unique<report::CsvReporter>());

    engine::Engine engine(cfg);
    const auto summary = engine.run(reporter);

    ASSERT_TRUE(std::filesystem::exists(dir + "/summary.json"));
    ASSERT_TRUE(std::filesystem::exists(dir + "/raw.jsonl"));
    ASSERT_TRUE(std::filesystem::exists(dir + "/report.csv"));

    std::ifstream summary_file(dir + "/summary.json");
    nlohmann::json summary_json;
    summary_file >> summary_json;
    EXPECT_EQ(summary_json["total_requests"].get<std::uint64_t>(), summary.total_requests);
    EXPECT_EQ(summary_json["succeeded"].get<std::uint64_t>(), summary.succeeded);
    ASSERT_FALSE(summary.goodput.has_value()) << "this run sets no SLO";
    EXPECT_TRUE(summary_json["goodput"].is_null());
    EXPECT_DOUBLE_EQ(summary_json["mean_output_tokens"].get<double>(), summary.mean_output_tokens);
    EXPECT_EQ(summary_json["finish_reasons"]["stop"].get<std::uint64_t>(), summary.finished_stop);
    EXPECT_EQ(summary_json["finish_reasons"]["length"].get<std::uint64_t>(),
              summary.finished_length);

    std::ifstream raw_file(dir + "/raw.jsonl");
    std::uint64_t raw_rows = 0;
    std::string line;
    while (std::getline(raw_file, line)) {
        if (!line.empty()) {
            const auto parsed = nlohmann::json::parse(line);  // throws on malformed JSON
            EXPECT_TRUE(parsed.is_object());
            ++raw_rows;
        }
    }
    // raw.jsonl documents every request including warm-up ones, so it may have more rows than
    // total_requests (which excludes warm-up) but never fewer.
    EXPECT_GE(raw_rows, summary.total_requests);

    std::ifstream csv_file(dir + "/report.csv");
    std::string header;
    std::getline(csv_file, header);
    EXPECT_FALSE(header.empty());
    std::uint64_t csv_rows = 0;
    while (std::getline(csv_file, line)) {
        if (!line.empty()) {
            ++csv_rows;
        }
    }
    EXPECT_EQ(csv_rows, raw_rows) << "CSV and JSONL document the same set of requests";

    std::filesystem::remove_all(dir);
}
