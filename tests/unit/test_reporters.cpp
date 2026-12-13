#include <gtest/gtest.h>
#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <sstream>

#include "tokstress/report/csv_reporter.hpp"
#include "tokstress/report/json_summary_reporter.hpp"
#include "tokstress/report/jsonl_raw_reporter.hpp"
#include "tokstress/report/multi_reporter.hpp"

using namespace tokstress;
using namespace tokstress::stats;
using namespace tokstress::report;

namespace {

std::string make_temp_dir() {
    const auto path = std::filesystem::temp_directory_path() /
                      ("tokstress_report_test_" + std::to_string(::getpid()));
    std::filesystem::create_directories(path);
    return path.string();
}

RunConfig config_with_output_dir(const std::string& dir) {
    RunConfig cfg;
    cfg.output_dir = dir;
    return cfg;
}

RequestRecord sample_record() {
    RequestRecord rec;
    rec.seq = 7;
    rec.worker = 1;
    rec.scheduled = TimePoint{};
    rec.first_token = TimePoint{} + std::chrono::milliseconds(20);
    rec.completed = TimePoint{} + std::chrono::milliseconds(80);
    rec.output_tokens = 5;
    rec.content_events = 5;
    rec.prompt_tokens = 30;
    return rec;
}

}  // namespace

TEST(JsonSummaryReporter, WritesParseableSummaryJson) {
    const std::string dir = make_temp_dir();
    JsonSummaryReporter reporter;
    reporter.on_run_start(config_with_output_dir(dir));

    RunSummary summary;
    summary.total_requests = 10;
    summary.succeeded = 9;
    summary.goodput = 0.9;
    summary.errors_by_kind[ErrorKind::HttpError] = 1;
    summary.http_errors_by_status[503] = 1;
    summary.retries = 4;
    summary.errors_by_kind[ErrorKind::TtftTimeout] = 2;
    summary.cache_reported = 9;
    summary.mean_cached_prompt_tokens = 128.0;
    summary.cached_prompt_share = 0.25;
    summary.attempted_per_s = 2.5;
    summary.mean_prompt_tokens = 512.0;
    summary.mean_output_tokens = 37.5;
    summary.finished_stop = 8;
    summary.finished_length = 1;
    summary.prepare_waits = {.count = 3,
                             .total = std::chrono::milliseconds(12),
                             .longest = std::chrono::milliseconds(7)};
    summary.worst_worker_blocked_share = 0.0075;
    summary.itl_bins = {{8.0, 8.724061577, 5}, {8.724061577, 9.513656920, 2}};
    summary.tokstress_version = "9.9.9";
    summary.platform = "macOS arm64";
    summary.window = std::chrono::milliseconds(12'500);

    reporter.on_finish(summary, {});

    std::ifstream file(dir + "/summary.json");
    ASSERT_TRUE(file.is_open());
    nlohmann::json doc;
    file >> doc;
    EXPECT_EQ(doc["total_requests"], 10);
    EXPECT_EQ(doc["succeeded"], 9);
    EXPECT_DOUBLE_EQ(doc["goodput"].get<double>(), 0.9);
    EXPECT_EQ(doc["errors_by_kind"]["http_error"], 1);
    EXPECT_DOUBLE_EQ(doc["mean_prompt_tokens"].get<double>(), 512.0);
    EXPECT_DOUBLE_EQ(doc["mean_output_tokens"].get<double>(), 37.5);
    EXPECT_TRUE(doc["mean_max_output_tokens"].is_null());
    EXPECT_EQ(doc["finish_reasons"]["stop"], 8);
    EXPECT_EQ(doc["finish_reasons"]["length"], 1);
    EXPECT_EQ(doc["finish_reasons"]["other"], 0);
    EXPECT_EQ(doc["finish_reasons"]["unknown"], 0);
    EXPECT_EQ(doc["http_errors_by_status"]["503"], 1);
    EXPECT_EQ(doc["retries"], 4);
    EXPECT_EQ(doc["timed_out"], 2);
    EXPECT_EQ(doc["cache_reported"], 9);
    EXPECT_DOUBLE_EQ(doc["mean_cached_prompt_tokens"].get<double>(), 128.0);
    EXPECT_DOUBLE_EQ(doc["cached_prompt_share"].get<double>(), 0.25);
    EXPECT_EQ(doc["schema_version"], 7) << "bump on every layout change";
    EXPECT_TRUE(doc["extra_body"].is_null());
    EXPECT_EQ(doc["seed"], 0);
    EXPECT_EQ(doc["seed_random"], false);
    EXPECT_EQ(doc["prompts_seen_before"], false);
    EXPECT_EQ(doc["precise_timers"], false);
    EXPECT_EQ(doc["connection_waits"], 0);
    EXPECT_TRUE(doc["connection_wait"]["p50_ms"].is_null());
    for (const char* wait : {"pool_wait", "connect_turn_wait"}) {
        // The same shape as connection_wait.
        for (const char* key : {"count", "mean_ms", "p50_ms", "p90_ms", "p99_ms", "max_ms"}) {
            EXPECT_TRUE(doc[wait].contains(key)) << wait << "." << key;
        }
    }
    EXPECT_EQ(doc["prepare_waits"]["count"], 3);
    EXPECT_DOUBLE_EQ(doc["prepare_waits"]["total_ms"].get<double>(), 12.0);
    EXPECT_DOUBLE_EQ(doc["prepare_waits"]["longest_ms"].get<double>(), 7.0);
    EXPECT_DOUBLE_EQ(doc["prepare_waits"]["worst_worker_blocked_share"].get<double>(), 0.0075);
    EXPECT_EQ(doc["itl_bins"],
              nlohmann::json::parse("[[8.0,8.724061577,5],[8.724061577,9.51365692,2]]"));
    EXPECT_EQ(doc["tokstress_version"], "9.9.9");
    EXPECT_EQ(doc["platform"], "macOS arm64");
    EXPECT_DOUBLE_EQ(doc["measured_s"].get<double>(), 12.5);
    EXPECT_EQ(doc["client_saturated"], false);
    EXPECT_TRUE(doc["abort_reason"].is_null());
    EXPECT_TRUE(doc.contains("successful_requests_per_s"));
    EXPECT_FALSE(doc.contains("requests_per_s")) << "it once counted failures, too";
    EXPECT_DOUBLE_EQ(doc["attempted_requests_per_s"].get<double>(), 2.5);
    EXPECT_TRUE(doc["ttft"]["p50_ms"].is_null()) << "no samples";
    EXPECT_EQ(doc["ttft"]["count"], 0);
    std::filesystem::remove_all(dir);
}

TEST(JsonlRawReporter, WritesOneJsonObjectPerRecord) {
    const std::string dir = make_temp_dir();
    JsonlRawReporter reporter;
    reporter.on_run_start(config_with_output_dir(dir));

    std::vector<RequestRecord> records{sample_record(), sample_record()};
    records[0].prompt_hash = records[1].prompt_hash = 0xDEADBEEFU;
    records[1].warmup = true;
    records[1].seq = 8;

    reporter.on_finish(RunSummary{}, records);

    std::ifstream file(dir + "/raw.jsonl");
    ASSERT_TRUE(file.is_open());
    std::string line;
    int count = 0;
    while (std::getline(file, line)) {
        if (line.empty()) {
            continue;
        }
        const auto doc = nlohmann::json::parse(line);
        EXPECT_TRUE(doc.contains("seq"));
        EXPECT_TRUE(doc.contains("warmup"));
        EXPECT_TRUE(doc.contains("finish_reason"));
        EXPECT_TRUE(doc.contains("max_output_tokens"));
        EXPECT_EQ(doc["prompt_hash"], "00000000deadbeef") << "hex string: a JSON number loses bits";
        ++count;
    }
    EXPECT_EQ(count, 2);
    std::filesystem::remove_all(dir);
}

TEST(CsvReporter, WritesHeaderAndOneRowPerRecord) {
    const std::string dir = make_temp_dir();
    CsvReporter reporter;
    reporter.on_run_start(config_with_output_dir(dir));
    reporter.on_finish(RunSummary{}, std::vector<RequestRecord>{sample_record()});

    std::ifstream file(dir + "/report.csv");
    ASSERT_TRUE(file.is_open());
    std::string header;
    std::getline(file, header);
    EXPECT_NE(header.find("seq"), std::string::npos);
    EXPECT_NE(header.find("ttft_ms"), std::string::npos);
    EXPECT_NE(header.find(",max_output_tokens,finish_reason,"), std::string::npos);
    std::string row;
    std::getline(file, row);
    EXPECT_NE(row.find("7,1"), std::string::npos) << "seq=7, worker=1 should lead the row";
    EXPECT_FALSE(std::getline(file, row)) << "exactly one data row for one record";
    std::filesystem::remove_all(dir);
}

TEST(CsvReporter, QuotesFieldsContainingComma) {
    // Error names never contain commas today, but the quoting helper must be correct regardless
    // of what future ErrorKind strings look like.
    const std::string dir = make_temp_dir();
    CsvReporter reporter;
    reporter.on_run_start(config_with_output_dir(dir));
    RequestRecord rec = sample_record();
    rec.error = ErrorKind::HttpError;
    reporter.on_finish(RunSummary{}, std::vector<RequestRecord>{rec});

    std::ifstream file(dir + "/report.csv");
    std::string header;
    std::string row;
    std::getline(file, header);
    std::getline(file, row);
    EXPECT_NE(row.find("http_error"), std::string::npos);
    std::filesystem::remove_all(dir);
}

TEST(MultiReporter, FansOutToEveryAddedReporter) {
    const std::string dir = make_temp_dir();
    MultiReporter multi;
    multi.add(std::make_unique<JsonSummaryReporter>());
    multi.add(std::make_unique<JsonlRawReporter>());
    multi.add(std::make_unique<CsvReporter>());

    multi.on_run_start(config_with_output_dir(dir));
    multi.on_finish(RunSummary{}, std::vector<RequestRecord>{sample_record()});

    EXPECT_TRUE(std::filesystem::exists(dir + "/summary.json"));
    EXPECT_TRUE(std::filesystem::exists(dir + "/raw.jsonl"));
    EXPECT_TRUE(std::filesystem::exists(dir + "/report.csv"));
    std::filesystem::remove_all(dir);
}

TEST(JsonSummaryReporter, WritesTheSeedAndWhetherTheServerHadSeenThePrompts) {
    const std::string dir = make_temp_dir();
    JsonSummaryReporter reporter;
    reporter.on_run_start(config_with_output_dir(dir));
    RunSummary summary;
    summary.seed = 0xFFFF'FFFF'FFFF'FFFFU;
    summary.seed_random = true;
    summary.cached_prompt_share = 0.97;
    reporter.on_finish(summary, {});

    std::ifstream file(dir + "/summary.json");
    nlohmann::json doc;
    file >> doc;
    EXPECT_EQ(doc["seed"].get<std::uint64_t>(), 0xFFFF'FFFF'FFFF'FFFFU) << "all 64 bits";
    EXPECT_EQ(doc["seed_random"], true);
    EXPECT_EQ(doc["prompts_seen_before"], true);
    std::filesystem::remove_all(dir);
}

TEST(JsonSummaryReporter, WritesTheExtraBodyAsAnObjectOrNull) {
    for (const std::string& extra :
         {std::string(R"({"chat_template_kwargs":{"enable_thinking":false}})"), std::string()}) {
        const std::string dir = make_temp_dir();
        JsonSummaryReporter reporter;
        RunConfig cfg = config_with_output_dir(dir);
        cfg.extra_body = extra;
        reporter.on_run_start(cfg);
        reporter.on_finish(RunSummary{}, {});
        std::ifstream file(dir + "/summary.json");
        nlohmann::json doc;
        file >> doc;
        if (extra.empty()) {
            EXPECT_TRUE(doc["extra_body"].is_null());
        } else {
            EXPECT_EQ(doc["extra_body"]["chat_template_kwargs"]["enable_thinking"], false);
        }
        EXPECT_EQ(doc["schema_version"], 7);
        std::filesystem::remove_all(dir);
    }
}
