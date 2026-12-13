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
    EXPECT_EQ(summary_json["tokstress_version"], TOKSTRESS_EXPECTED_VERSION);
    EXPECT_FALSE(summary_json["platform"].get<std::string>().empty());
    EXPECT_DOUBLE_EQ(summary_json["measured_s"].get<double>(), 0.5) << "the duration: no abort";
    EXPECT_EQ(summary_json["itl_bins"].size(), summary.itl_bins.size());
    std::uint64_t itl_gaps = 0;
    for (const auto& bin : summary_json["itl_bins"]) {
        itl_gaps += bin[2].get<std::uint64_t>();
    }
    EXPECT_EQ(itl_gaps, static_cast<std::uint64_t>(summary.itl.count))
        << "every gap the ITL percentiles come from";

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

// t_ms and end_ms place every request in the run, from the start of the measurement window: what
// the HTML report's timelines are built from, whether at the end of the run or from the files.
TEST(OutputsIntegration, RawJsonlPlacesEveryRequestInTheRun) {
    mock::MockConfig mock_cfg;
    mock_cfg.ttft = std::chrono::milliseconds(10);
    mock_cfg.output_tokens = 4;
    mock::MockServer server(mock_cfg);
    server.start();

    const std::string dir = (std::filesystem::temp_directory_path() /
                             ("tokstress_times_test_" + std::to_string(::getpid())))
                                .string();
    RunConfig cfg = test::config_for(server);
    cfg.warmup = std::chrono::milliseconds(200);
    cfg.duration = std::chrono::milliseconds(400);
    cfg.output_dir = dir;
    report::MultiReporter reporter;
    reporter.add(std::make_unique<report::JsonlRawReporter>());
    const auto summary = engine::Engine(cfg).run(reporter);
    ASSERT_GT(summary.total_requests, 0U);

    std::ifstream raw_file(dir + "/raw.jsonl");
    const double duration_ms = 400.0;
    int warmup_rows = 0;
    int measured_rows = 0;
    for (std::string line; std::getline(raw_file, line);) {
        const auto row = nlohmann::json::parse(line);
        ASSERT_TRUE(row.contains("t_ms")) << line;
        const double t = row["t_ms"].get<double>();
        // A request is warm-up exactly when it was scheduled before the window started.
        EXPECT_EQ(row["warmup"].get<bool>(), t < 0.0) << line;
        (t < 0.0 ? warmup_rows : measured_rows)++;
        EXPECT_LT(t, duration_ms) << "nothing is scheduled after the planned end";
        if (row["truncated"].get<bool>()) {
            EXPECT_FALSE(row.contains("end_ms")) << line;
            continue;
        }
        ASSERT_TRUE(row.contains("end_ms")) << line;
        EXPECT_GE(row["end_ms"].get<double>(), t) << line;
        if (row.contains("e2e_ms")) {
            EXPECT_NEAR(row["end_ms"].get<double>() - t, row["e2e_ms"].get<double>(), 1e-6) << line;
        }
    }
    EXPECT_GT(warmup_rows, 0);
    EXPECT_GT(measured_rows, 0);
    std::filesystem::remove_all(dir);
}
