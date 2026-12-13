#include <gtest/gtest.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include "test_helpers.hpp"
#include "tokstress/engine/engine.hpp"
#include "tokstress/report/html_reporter.hpp"
#include "tokstress/report/json_summary_reporter.hpp"
#include "tokstress/report/multi_reporter.hpp"
#include "tokstress/report/run_reporter.hpp"

// report.html is written after the run has fully ended (spec 3.1), last of the outputs, and a page
// that cannot be written changes nothing else (spec 3.4).

using namespace tokstress;
using namespace std::chrono_literals;

namespace {

std::string temp_dir(const std::string& name) {
    const auto dir = std::filesystem::temp_directory_path() /
                     ("tokstress_html_" + name + "_" + std::to_string(::getpid()));
    std::filesystem::remove_all(dir);
    return dir.string();
}

std::string read_file(const std::filesystem::path& path) {
    std::ifstream file(path);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

/// The HtmlReporter, and what the world looked like when it started and when it was done.
class Observed final : public report::Reporter {
public:
    explicit Observed(const mock::MockServer& server) : server_(server) {}
    void on_run_start(const RunConfig& config) override { inner_.on_run_start(config); }
    void on_finish(const stats::RunSummary& summary,
                   std::span<const stats::RequestRecord> records) override {
        started = tokstress::now();
        requests_at_start = server_.request_count();
        for (const auto& r : records) {
            last_completed = std::max(last_completed, r.completed);
        }
        inner_.on_finish(summary, records);
        requests_at_end = server_.request_count();
    }

    TimePoint started{};
    TimePoint last_completed{};
    std::size_t requests_at_start = 0;
    std::size_t requests_at_end = 0;

private:
    const mock::MockServer& server_;
    report::HtmlReporter inner_;
};

}  // namespace

TEST(HtmlReport, StartsOnlyAfterTheEngineHasStopped) {
    mock::MockConfig mock_cfg;
    mock_cfg.ttft = 20ms;
    mock_cfg.itl = 5ms;
    mock_cfg.output_tokens = 4;
    mock::MockServer server(mock_cfg);
    server.start();
    RunConfig cfg = test::config_for(server);
    cfg.output_dir = temp_dir("after");
    cfg.warmup = 200ms;

    report::MultiReporter reporter;
    auto observed = std::make_unique<Observed>(server);
    auto& probe = *observed;
    reporter.add(std::make_unique<report::JsonSummaryReporter>());
    reporter.add(std::move(observed));
    const auto summary = engine::Engine(cfg).run(reporter);
    ASSERT_GT(summary.total_requests, 0U);
    ASSERT_NE(probe.started, TimePoint{});

    // Every request had completed, and the planned run was over, before the report began.
    EXPECT_GE(probe.started, probe.last_completed);
    EXPECT_GE(probe.started, summary.window_start + cfg.duration);
    // No request reached the server while the report was built, or after.
    EXPECT_EQ(probe.requests_at_start, probe.requests_at_end);
    EXPECT_EQ(server.request_count(), probe.requests_at_end);
    EXPECT_TRUE(std::filesystem::exists(cfg.output_dir + "/report.html"));
    std::filesystem::remove_all(cfg.output_dir);
}

TEST(HtmlReport, IsTheLastOutputOfARun) {
    mock::MockServer server(mock::MockConfig{});
    server.start();
    RunConfig cfg = test::config_for(server);
    cfg.output_dir = temp_dir("last");
    auto reporter = report::make_run_reporter(/*summary_table=*/false);
    testing::internal::CaptureStdout();
    (void)engine::Engine(cfg).run(reporter);
    const std::string out = testing::internal::GetCapturedStdout();
    const auto when = [&](const char* file) {
        return std::filesystem::last_write_time(std::filesystem::path(cfg.output_dir) / file);
    };
    for (const char* file : {"summary.json", "raw.jsonl", "report.csv"}) {
        EXPECT_LE(when(file), when("report.html")) << file << " is written before the page";
    }
    EXPECT_EQ(out, "report: " + cfg.output_dir + "/report.html\n");
    std::filesystem::remove_all(cfg.output_dir);
}

TEST(HtmlReport, ReporterWritesNothingWithHtmlOff) {
    RunConfig cfg;
    cfg.output_dir = temp_dir("off");
    std::filesystem::create_directories(cfg.output_dir);
    cfg.html = false;
    report::HtmlReporter reporter;
    reporter.on_run_start(cfg);
    testing::internal::CaptureStdout();
    reporter.on_finish(stats::RunSummary{}, {});
    EXPECT_EQ(testing::internal::GetCapturedStdout(), "");
    EXPECT_FALSE(std::filesystem::exists(cfg.output_dir + "/report.html"));
    std::filesystem::remove_all(cfg.output_dir);
}

TEST(HtmlReport, AFailureIsOneWarningAndNeverAnException) {
    RunConfig cfg;
    cfg.output_dir = temp_dir("blocked");
    std::filesystem::create_directories(cfg.output_dir + "/report.html");  // cannot be replaced
    report::HtmlReporter reporter;
    reporter.on_run_start(cfg);
    testing::internal::CaptureStdout();
    testing::internal::CaptureStderr();
    EXPECT_NO_THROW(reporter.on_finish(stats::RunSummary{}, {}));
    const std::string err = testing::internal::GetCapturedStderr();
    EXPECT_EQ(testing::internal::GetCapturedStdout(), "") << "no report: line";
    EXPECT_EQ(err.rfind("tokstress: warning: " + cfg.output_dir + "/report.html not written: ", 0),
              0U)
        << err;
    EXPECT_EQ(std::count(err.begin(), err.end(), '\n'), 1);
    EXPECT_FALSE(std::filesystem::exists(cfg.output_dir + "/report.html.tmp"));
    std::filesystem::remove_all(cfg.output_dir);
}

TEST(HtmlReport, ASweepLevelsPageLinksBackAndPrintsNothing) {
    RunConfig cfg;
    cfg.output_dir = temp_dir("level");
    std::filesystem::create_directories(cfg.output_dir);
    report::HtmlReporter reporter(report::SweepStepLink{2, 4.0, "../report.html"});
    reporter.on_run_start(cfg);
    testing::internal::CaptureStdout();
    reporter.on_finish(stats::RunSummary{}, {});
    EXPECT_EQ(testing::internal::GetCapturedStdout(), "") << "the sweep prints one line for all";
    EXPECT_NE(read_file(cfg.output_dir + "/report.html").find("\"sweep_page\":\"../report.html\""),
              std::string::npos);
    std::filesystem::remove_all(cfg.output_dir);
}

TEST(HtmlReport, WritingReplacesTheFileWholeOrNotAtAll) {
    const auto dir = std::filesystem::path(temp_dir("atomic"));
    std::filesystem::create_directories(dir);
    report::write_file_atomically(dir / "a.html", "first");
    report::write_file_atomically(dir / "a.html", "second");
    EXPECT_EQ(read_file(dir / "a.html"), "second");
    EXPECT_FALSE(std::filesystem::exists(dir / "a.html.tmp"));
    EXPECT_ANY_THROW(report::write_file_atomically(dir / "missing" / "a.html", "x"));
    std::filesystem::create_directories(dir / "b.html");
    EXPECT_ANY_THROW(report::write_file_atomically(dir / "b.html", "x"));
    EXPECT_FALSE(std::filesystem::exists(dir / "b.html.tmp")) << "removed after the failure";
    std::filesystem::remove_all(dir);
}

TEST(HtmlReport, TheSweepPageWhileRunningAndItsFailures) {
    RunConfig base;
    base.output_dir = temp_dir("sweep_page");
    std::filesystem::create_directories(base.output_dir);
    base.sweep.levels = "1,2";
    engine::SweepResult so_far;
    so_far.levels = {1, 2};
    so_far.steps.push_back({1, base.output_dir + "/step-01-c1", stats::RunSummary{}, true});
    testing::internal::CaptureStderr();
    EXPECT_FALSE(report::write_sweep_page(so_far, base, /*complete=*/false).has_value());
    EXPECT_NE(read_file(report::sweep_page_path(base)).find("sweep incomplete: 1 of 2 levels run"),
              std::string::npos);

    base.html = false;
    std::filesystem::remove(report::sweep_page_path(base));
    EXPECT_FALSE(report::write_sweep_page(so_far, base, true).has_value());
    EXPECT_FALSE(std::filesystem::exists(report::sweep_page_path(base)));

    base.html = true;
    std::filesystem::create_directories(report::sweep_page_path(base));
    const auto error = report::write_sweep_page(so_far, base, true);
    EXPECT_TRUE(error.has_value()) << "the reason, for the caller to warn once";
    EXPECT_EQ(testing::internal::GetCapturedStderr(), "") << "it does not warn itself";
    std::filesystem::remove_all(base.output_dir);
}
