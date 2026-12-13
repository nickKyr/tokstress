#include <gtest/gtest.h>
#include <unistd.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <nlohmann/json.hpp>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "tokstress/report/csv_reporter.hpp"
#include "tokstress/report/jsonl_raw_reporter.hpp"

// raw.jsonl and report.csv write the same per-request fields, from one list.

using namespace tokstress;
using namespace std::chrono_literals;

namespace {

/// Somewhere on the steady clock, as in a real run (the epoch means "not set").
const TimePoint kBase = TimePoint{} + 10s;
/// The measurement window starts 2 ms before the first record is scheduled.
const TimePoint kWindowStart = kBase - 2ms;

/// Records covering every field: set and unset optionals, a failure, warm-up, truncation,
/// fractional milliseconds.
std::vector<stats::RequestRecord> varied_records() {
    std::vector<stats::RequestRecord> records(3);
    auto& ok = records[0];
    ok.seq = 41;
    ok.worker = 3;
    ok.http_status = 200;
    ok.retries = 1;
    ok.finish_reason = FinishReason::Stop;
    ok.scheduled = kBase;
    ok.sent = kBase + 250us;
    ok.connection_wait = 1500us;
    ok.first_token = kBase + 20123456ns;
    ok.completed = kBase + 81000001ns;
    ok.prompt_tokens = 30;
    ok.output_tokens = 7;
    ok.content_events = 7;
    ok.cached_prompt_tokens = 12;
    ok.prefix_group = 2;
    ok.prompt_hash = 0xDEADBEEFU;
    ok.max_output_tokens = 64;

    auto& failed = records[1];
    failed.seq = 42;
    failed.warmup = true;
    failed.error = ErrorKind::HttpError;
    failed.http_status = 404;
    failed.tokens_estimated = true;
    failed.prompt_hash = 0xFFFFFFFFFFFFFFFFULL;
    failed.scheduled = kBase - 5ms;  // in the warm-up
    failed.completed = kBase - 4ms;  // a failure completes, too

    auto& cut = records[2];
    cut.seq = 43;
    cut.truncated = true;
    cut.scheduled = kBase + 3ms;
    cut.first_token = kBase + 8ms;  // never completed
    cut.content_events = 1;
    cut.output_tokens = 1;
    return records;
}

std::string read(const std::filesystem::path& path) {
    std::ifstream file(path);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

/// Writes `records` with both reporters to a temporary directory and returns {jsonl, csv}.
std::pair<std::string, std::string> write_both(const std::vector<stats::RequestRecord>& records,
                                               TimePoint window_start = kWindowStart) {
    const auto dir = std::filesystem::temp_directory_path() /
                     ("tokstress_record_fields_" + std::to_string(::getpid()));
    RunConfig cfg;
    cfg.output_dir = dir.string();
    report::JsonlRawReporter jsonl;
    report::CsvReporter csv;
    jsonl.on_run_start(cfg);
    csv.on_run_start(cfg);
    stats::RunSummary summary;
    summary.window_start = window_start;
    jsonl.on_finish(summary, records);
    csv.on_finish(summary, records);
    auto result = std::make_pair(read(dir / "raw.jsonl"), read(dir / "report.csv"));
    std::filesystem::remove_all(dir);
    return result;
}

}  // namespace

TEST(RecordFields, TheCsvHeaderAndTheJsonlKeysAreTheSameSet) {
    const auto [jsonl, csv] = write_both(varied_records());
    // The first record sets every field, so its JSONL row has every key.
    const auto row = nlohmann::json::parse(jsonl.substr(0, jsonl.find('\n')));
    std::set<std::string> keys;
    for (const auto& [key, value] : row.items()) {
        keys.insert(key);
    }
    std::set<std::string> columns;
    std::stringstream header(csv.substr(0, csv.find('\n')));
    for (std::string column; std::getline(header, column, ',');) {
        EXPECT_TRUE(columns.insert(column).second) << "duplicate column " << column;
    }
    EXPECT_EQ(columns, keys);
    EXPECT_EQ(columns.size(), 22U);
}

TEST(RecordFields, JsonlIsUnchangedButForTheTimesInTheRun) {
    // Byte for byte what raw.jsonl was before the two reporters shared their field list, plus t_ms
    // and end_ms (0.5.0).
    const auto [jsonl, csv] = write_both(varied_records());
    EXPECT_EQ(
        jsonl,
        R"({"cached_prompt_tokens":12,"connection_wait_ms":1.5,"e2e_ms":81.000001,"end_ms":83.000001,"error":"none","finish_reason":"stop","http_status":200,"max_output_tokens":64,"output_tokens":7,"prefix_group":2,"prompt_hash":"00000000deadbeef","prompt_tokens":30,"retries":1,"schedule_delay_ms":-1.25,"seq":41,"t_ms":2.0,"tokens_estimated":false,"tpot_ms":10.14609,"truncated":false,"ttft_ms":20.123456,"warmup":false,"worker":3}
{"connection_wait_ms":0.0,"end_ms":-2.0,"error":"http_error","finish_reason":"unknown","http_status":404,"max_output_tokens":0,"output_tokens":0,"prefix_group":0,"prompt_hash":"ffffffffffffffff","prompt_tokens":0,"retries":0,"schedule_delay_ms":0.0,"seq":42,"t_ms":-3.0,"tokens_estimated":true,"truncated":false,"warmup":true,"worker":0}
{"connection_wait_ms":0.0,"error":"none","finish_reason":"unknown","http_status":0,"max_output_tokens":0,"output_tokens":1,"prefix_group":0,"prompt_hash":"0000000000000000","prompt_tokens":0,"retries":0,"schedule_delay_ms":0.0,"seq":43,"t_ms":5.0,"tokens_estimated":false,"truncated":true,"warmup":false,"worker":0}
)");
}

TEST(RecordFields, CsvKeepsItsColumnsAndEndsWithTheTimesInTheRun) {
    // The columns from before, then prompt_hash (0.3.1), t_ms and end_ms (0.5.0) at the end; times
    // as raw.jsonl writes them.
    const auto [jsonl, csv] = write_both(varied_records());
    EXPECT_EQ(
        csv,
        "seq,worker,warmup,truncated,error,http_status,prefix_group,prompt_tokens,"
        "output_tokens,max_output_tokens,finish_reason,tokens_estimated,schedule_delay_ms,"
        "ttft_ms,tpot_ms,e2e_ms,retries,connection_wait_ms,cached_prompt_tokens,prompt_hash,t_ms,"
        "end_ms\n"
        "41,3,0,0,none,200,2,30,7,64,stop,0,-1.25,20.123456,10.14609,81.000001,1,1.5,12,"
        "00000000deadbeef,2.0,83.000001\n"
        "42,0,1,0,http_error,404,0,0,0,0,unknown,1,0.0,,,,0,0.0,,ffffffffffffffff,-3.0,-2.0\n"
        "43,0,0,1,none,0,0,0,1,0,unknown,0,0.0,,,,0,0.0,,0000000000000000,5.0,\n");
}

TEST(RecordFields, CsvAndJsonlCarryTheSameNumbersForLongRequests) {
    // 123456.789 ms: six significant digits would round it to 123457.
    auto records = varied_records();
    records.resize(1);
    auto& rec = records[0];
    rec.connection_wait = 123456789us;
    rec.first_token = rec.scheduled + 123456789us;
    rec.completed = rec.first_token + 987654321ns;
    const auto [jsonl, csv] = write_both(records);
    const auto row = nlohmann::json::parse(jsonl.substr(0, jsonl.find('\n')));

    const auto lines = csv.find('\n');
    std::stringstream header(csv.substr(0, lines));
    std::stringstream cells(csv.substr(lines + 1, csv.find('\n', lines + 1) - lines - 1));
    std::string column;
    std::string cell;
    int compared = 0;
    while (std::getline(header, column, ',') && std::getline(cells, cell, ',')) {
        if (row.at(column).is_number()) {
            EXPECT_EQ(cell, row.at(column).dump()) << column;
            ++compared;
        }
    }
    EXPECT_EQ(compared, 16);  // every count and time; the rest are flags and text
    EXPECT_EQ(row.at("ttft_ms").dump(), "123456.789");
    EXPECT_NE(csv.find(",123456.789,"), std::string::npos) << csv;
}

TEST(RecordFields, TimesInTheRunAreRelativeToTheMeasurementWindow) {
    const auto records = varied_records();
    const auto [jsonl, csv] = write_both(records);
    std::vector<nlohmann::json> rows;
    std::stringstream lines(jsonl);
    for (std::string line; std::getline(lines, line);) {
        rows.push_back(nlohmann::json::parse(line));
    }
    ASSERT_EQ(rows.size(), 3U);
    EXPECT_DOUBLE_EQ(rows[0]["t_ms"].get<double>(), 2.0) << "scheduled 2 ms into the window";
    EXPECT_DOUBLE_EQ(rows[0]["end_ms"].get<double>() - rows[0]["t_ms"].get<double>(),
                     rows[0]["e2e_ms"].get<double>())
        << "for a success, end - start is its e2e";
    EXPECT_LT(rows[1]["t_ms"].get<double>(), 0.0) << "warm-up comes before the window";
    EXPECT_TRUE(rows[1].contains("end_ms")) << "a failed request has an end, too";
    EXPECT_FALSE(rows[1].contains("e2e_ms")) << "but no latency";
    EXPECT_FALSE(rows[2].contains("end_ms")) << "truncated: it never completed";
}

TEST(RecordFields, TimesInTheRunAreLeftOutWhenTheWindowIsUnknown) {
    // Reporters fed a summary that did not come from a run: no times relative to the epoch.
    const auto [jsonl, csv] = write_both(varied_records(), TimePoint{});
    EXPECT_EQ(jsonl.find("\"t_ms\""), std::string::npos) << jsonl;
    EXPECT_EQ(jsonl.find("\"end_ms\""), std::string::npos) << jsonl;
    EXPECT_NE(csv.find(",00000000deadbeef,,\n"), std::string::npos) << "empty cells: " << csv;
}
