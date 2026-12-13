#include <gtest/gtest.h>
#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <nlohmann/json.hpp>
#include <random>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

#include "test_helpers.hpp"
#include "tokstress/cli.hpp"
#include "tokstress/engine/engine.hpp"
#include "tokstress/report/csv_reporter.hpp"
#include "tokstress/report/html_reporter.hpp"
#include "tokstress/report/json_summary_reporter.hpp"
#include "tokstress/report/jsonl_raw_reporter.hpp"
#include "tokstress/report/multi_reporter.hpp"
#include "tokstress/report/report_command.hpp"

// `tokstress report <dir>` (docs/design.md 10.11) on the committed results in
// tests/fixtures/report_dirs: a run and a sweep recorded with this version, and variants derived
// from them as older versions wrote them (see each test).

using namespace tokstress;
namespace fs = std::filesystem;
using nlohmann::json;

namespace {

/// A copy of a fixture directory to work in: the command writes report.html into it.
fs::path copy_of(const std::string& name) {
    const fs::path to =
        fs::temp_directory_path() / ("tokstress_report_cmd_" + std::to_string(::getpid())) / name;
    fs::remove_all(to);
    fs::create_directories(to.parent_path());
    fs::copy(fs::path(TOKSTRESS_FIXTURES_DIR) / "report_dirs" / name, to,
             fs::copy_options::recursive);
    return to;
}

struct Result {
    int exit_code = 0;
    std::string out;
    std::string err;
};

Result run_report(const std::vector<std::string>& args) {
    std::vector<const char*> argv{"report"};
    for (const auto& a : args) {
        argv.push_back(a.c_str());
    }
    std::ostringstream out;
    std::ostringstream err;
    const int code = report::report_command(static_cast<int>(argv.size()), argv.data(), out, err);
    return {code, out.str(), err.str()};
}

std::string read_file(const fs::path& path) {
    std::ifstream file(path);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

/// The data embedded in a page.
json page_data(const fs::path& page) {
    const std::string html = read_file(page);
    static const std::regex kBlock(R"re(id="tokstress-data">([\s\S]*?)</script>)re");
    std::smatch m;
    if (!std::regex_search(html, m, kBlock)) {
        ADD_FAILURE() << "no data block in " << page;
        return {};
    }
    return json::parse(m[1].str());
}

}  // namespace

TEST(ReportCommand, ACurrentRunGetsTheFullPage) {
    const auto dir = copy_of("run");
    const auto r = run_report({dir.string()});
    ASSERT_EQ(r.exit_code, 0) << r.err;
    EXPECT_EQ(r.out, "report: " + (dir / "report.html").string() + "\n");
    const auto data = page_data(dir / "report.html");
    EXPECT_TRUE(data["timeline"].contains("t_s")) << "t_ms and end_ms are there";
    EXPECT_FALSE(data["distributions"]["itl"]["bins"].empty()) << "itl_bins in summary.json";
    EXPECT_FALSE(data["run"]["platform"].is_null());
    EXPECT_EQ(data["run"]["model"], "fixture-model");
    EXPECT_EQ(data["run"]["seed"], "7");
}

TEST(ReportCommand, ARebuiltPageIsTheOneTheRunWrote) {
    // A run in-process writes its files and its page; the command builds the page again from the
    // files. Only the time it was made differs: client health included.
    mock::MockServer server(mock::MockConfig{});
    server.start();
    RunConfig cfg = test::config_for(server);
    cfg.output_dir =
        (fs::temp_directory_path() / ("tokstress_report_cmd_rebuild_" + std::to_string(::getpid())))
            .string();
    fs::remove_all(cfg.output_dir);
    cfg.warmup = std::chrono::milliseconds(200);
    cfg.slo.ttft = std::chrono::milliseconds(50);
    cfg.max_connections = 2;  // 8 streams: requests queue for a connection, so waits are not 0
    fs::create_directories(cfg.output_dir);
    std::ofstream(fs::path(cfg.output_dir) / "config.toml") << config_file(cfg);
    report::MultiReporter reporter;
    reporter.add(std::make_unique<report::JsonSummaryReporter>());
    reporter.add(std::make_unique<report::JsonlRawReporter>());
    reporter.add(std::make_unique<report::HtmlReporter>());
    testing::internal::CaptureStdout();
    (void)engine::Engine(cfg).run(reporter);
    (void)testing::internal::GetCapturedStdout();
    auto original = page_data(fs::path(cfg.output_dir) / "report.html");

    ASSERT_EQ(run_report({cfg.output_dir}).exit_code, 0);
    auto rebuilt = page_data(fs::path(cfg.output_dir) / "report.html");
    EXPECT_EQ(rebuilt["client_health"], original["client_health"]);
    EXPECT_GT(original["client_health"]["connection_wait"]["waits"], 0);
    EXPECT_GT(original["client_health"]["connection_wait"]["p50_ms"], 0.0);
    original.erase("generated_at");
    rebuilt.erase("generated_at");
    EXPECT_EQ(rebuilt, original);
    fs::remove_all(cfg.output_dir);
}

TEST(ReportCommand, OlderResultsGetEverythingButTheTimelines) {
    // As 0.4.0 wrote them: summary.json schema 6 (no itl_bins, tokstress_version, platform,
    // measured_s), raw.jsonl without t_ms and end_ms.
    const auto dir = copy_of("run_v0.4");
    const auto r = run_report({dir.string()});
    ASSERT_EQ(r.exit_code, 0) << r.err;
    const auto data = page_data(dir / "report.html");
    EXPECT_EQ(data["timeline"], json({{"reason", "no_times"}}));
    EXPECT_FALSE(data["distributions"]["ttft"]["bins"].empty()) << "from raw.jsonl";
    EXPECT_TRUE(data["distributions"]["itl"]["bins"].is_null()) << "schema 6: percentiles only";
    EXPECT_FALSE(data["distributions"]["itl"]["p50_ms"].is_null());
    EXPECT_FALSE(data["run"]["tokstress_version"].is_null()) << "from config.toml's first line";
    EXPECT_TRUE(data["run"]["platform"].is_null()) << "recorded nowhere before schema 7";
}

TEST(ReportCommand, WithoutRawJsonlItIsASummaryOnlyPage) {
    const auto dir = copy_of("run_summary_only");
    ASSERT_EQ(run_report({dir.string()}).exit_code, 0);
    const auto data = page_data(dir / "report.html");
    EXPECT_EQ(data["timeline"], json({{"reason", "no_records"}}));
    EXPECT_TRUE(data["distributions"]["ttft"]["bins"].is_null());
    EXPECT_FALSE(data["distributions"]["itl"]["bins"].empty()) << "itl_bins are in summary.json";
    EXPECT_FALSE(data["headline"]["ttft_p50_ms"].is_null());
}

TEST(ReportCommand, WithoutConfigTomlTheSettingsAreNotGuessed) {
    const auto dir = copy_of("run_summary_only");
    fs::remove(dir / "config.toml");
    ASSERT_EQ(run_report({dir.string()}).exit_code, 0);
    const auto data = page_data(dir / "report.html");
    EXPECT_TRUE(data["config_toml"].is_null());
    EXPECT_EQ(data["run"]["url"], "not recorded (no config.toml)") << "not the default URL";
}

TEST(ReportCommand, ANewerSummaryIsAClearErrorAndNoPage) {
    const auto dir = copy_of("run_newer_schema");
    const auto r = run_report({dir.string()});
    EXPECT_EQ(r.exit_code, 1);
    EXPECT_NE(r.err.find((dir / "summary.json").string()), std::string::npos) << r.err;
    EXPECT_NE(r.err.find("schema_version 99, newer than this tokstress reads (7)"),
              std::string::npos)
        << r.err;
    EXPECT_EQ(r.out, "");
    EXPECT_FALSE(fs::exists(dir / "report.html"));
}

TEST(ReportCommand, ASweepGetsEveryLevelsPageAndItsOwn) {
    const auto dir = copy_of("sweep");
    const auto r = run_report({dir.string()});
    ASSERT_EQ(r.exit_code, 0) << r.err;
    for (const char* level : {"step-01-c1", "step-02-c2"}) {
        EXPECT_NE(r.out.find("report: " + (dir / level / "report.html").string()),
                  std::string::npos)
            << r.out;
        EXPECT_EQ(page_data(dir / level / "report.html")["run"]["sweep_step"]["sweep_page"],
                  "../report.html");
    }
    const auto sweep = page_data(dir / "report.html");
    EXPECT_EQ(sweep["kind"], "sweep");
    EXPECT_TRUE(sweep["sweep"]["complete"]);
    EXPECT_EQ(sweep["sweep"]["steps"][1]["page"], "step-02-c2/report.html");
    EXPECT_FALSE(sweep["sweep"]["conclusion"].empty());
    EXPECT_EQ(r.out.rfind("report: " + (dir / "report.html").string()),
              r.out.size() - ("report: " + (dir / "report.html").string() + "\n").size())
        << "the sweep's page last";
}

TEST(ReportCommand, ASweepWithANewerLevelGetsNoPageAtAll) {
    const auto dir = copy_of("sweep_newer_level");
    const auto r = run_report({dir.string()});
    EXPECT_EQ(r.exit_code, 1);
    EXPECT_NE(r.err.find("schema_version 99"), std::string::npos) << r.err;
    EXPECT_FALSE(fs::exists(dir / "report.html"));
    EXPECT_FALSE(fs::exists(dir / "step-01-c1" / "report.html")) << "not even the readable level";
}

TEST(ReportCommand, UsageAndUnreadableDirectories) {
    EXPECT_EQ(run_report({}).exit_code, 2) << "no directory";
    EXPECT_EQ(run_report({"a", "b"}).exit_code, 2) << "two";
    EXPECT_EQ(run_report({"--concurrency", "4", "a"}).exit_code, 2) << "no run options";
    const auto help = run_report({"--help"});
    EXPECT_EQ(help.exit_code, 0);
    EXPECT_NE(help.out.find("results-dir"), std::string::npos);
    const auto missing = run_report({"/nonexistent/tokstress"});
    EXPECT_EQ(missing.exit_code, 1);
    EXPECT_NE(missing.err.find("is not a directory"), std::string::npos);
    const auto empty =
        fs::temp_directory_path() / ("tokstress_report_empty_" + std::to_string(::getpid()));
    fs::create_directories(empty);
    const auto none = run_report({empty.string()});
    EXPECT_EQ(none.exit_code, 1);
    EXPECT_NE(none.err.find("neither summary.json nor sweep.json"), std::string::npos) << none.err;
    fs::remove_all(empty);
}

TEST(ReportCommand, ANewerSweepIsAClearErrorAndNoPage) {
    const auto dir = copy_of("sweep");
    auto sweep = json::parse(read_file(dir / "sweep.json"));
    sweep["schema_version"] = 99;
    std::ofstream(dir / "sweep.json") << sweep.dump();
    const auto r = run_report({dir.string()});
    EXPECT_EQ(r.exit_code, 1);
    EXPECT_NE(r.err.find("sweep.json has schema_version 99"), std::string::npos) << r.err;
    EXPECT_FALSE(fs::exists(dir / "report.html"));
    EXPECT_FALSE(fs::exists(dir / "step-01-c1" / "report.html"));
}

TEST(ReportCommand, SummaryJsonReadsBackToTheSameTimes) {
    // Every time in summary.json is written in ms from nanoseconds; reading it back must give the
    // same nanoseconds, or a rebuilt page would differ from the original in the last digit.
    std::mt19937_64 rng(3);
    std::uniform_int_distribution<std::int64_t> ns(1, 600'000'000'000);
    for (int i = 0; i < 1'000; ++i) {
        stats::RunSummary summary;
        summary.ttft = {Duration(ns(rng)), Duration(ns(rng)), Duration(ns(rng)),
                        Duration(ns(rng)), Duration(ns(rng)), 5};
        summary.prepare_waits.total = Duration(ns(rng));
        {
            const auto dir = fs::temp_directory_path() /
                             ("tokstress_report_cmd_roundtrip_" + std::to_string(::getpid()));
            RunConfig cfg;
            cfg.output_dir = dir.string();
            report::JsonSummaryReporter writer;
            writer.on_run_start(cfg);
            writer.on_finish(summary, {});
            const auto back =
                report::summary_from_json(json::parse(read_file(dir / "summary.json")));
            ASSERT_EQ(back.ttft.mean, summary.ttft.mean);
            ASSERT_EQ(back.ttft.p50, summary.ttft.p50);
            ASSERT_EQ(back.ttft.p99, summary.ttft.p99);
            ASSERT_EQ(back.ttft.max, summary.ttft.max);
            ASSERT_EQ(back.prepare_waits.total, summary.prepare_waits.total);
            if (i == 999) {
                fs::remove_all(dir);
            }
        }
    }
}
