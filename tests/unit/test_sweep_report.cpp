#include <gtest/gtest.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <sstream>
#include <string>
#include <vector>

#include "tokstress/engine/sweep_runner.hpp"
#include "tokstress/report/json_summary_reporter.hpp"
#include "tokstress/report/sweep_report.hpp"

using namespace tokstress;
using namespace std::chrono_literals;
using engine::KneeBasis;
using engine::SweepResult;
using engine::SweepStep;
using engine::SweepStop;
using report::Platform;

namespace {

RunConfig base_config(bool slo = true) {
    RunConfig cfg;
    cfg.model = "m";
    cfg.sweep.levels = "1:8:x2";
    if (slo) {
        cfg.slo.ttft = 500ms;
    }
    return cfg;
}

stats::RunSummary summary(double tokens_per_s, std::optional<double> goodput) {
    stats::RunSummary s;
    s.total_requests = 20;
    s.succeeded = 19;
    s.errors_by_kind[ErrorKind::HttpError] = 1;
    s.requests_per_s = tokens_per_s / 10.0;
    s.output_tokens_per_s = tokens_per_s;
    s.goodput = goodput;
    s.ttft.count = 19;
    s.ttft.p50 = 40ms;
    s.ttft.p99 = 45ms;
    s.tpot.count = 19;
    s.tpot.p50 = 9ms;
    return s;
}

/// A finished SLO sweep over 1, 2, 4, 8 that stopped below the threshold at 4: the knee is 2.
SweepResult knee_at_two() {
    SweepResult r;
    r.levels = {1, 2, 4, 8};
    r.basis = KneeBasis::Slo;
    r.steps = {SweepStep{1, "out/step-01-c1", summary(100, 1.0), true},
               SweepStep{2, "out/step-02-c2", summary(200, 0.95), true},
               SweepStep{4, "out/step,03-c4", summary(210, 0.5), false}};
    r.stop = SweepStop::BelowGoodput;
    engine::conclude(r);
    return r;
}

/// A directory removed again at the end of the test.
class TempDir {
public:
    TempDir()
        : path_(std::filesystem::temp_directory_path() /
                ("tokstress_sweep_report_" + std::to_string(::getpid()))) {
        std::filesystem::remove_all(path_);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
    ~TempDir() { std::filesystem::remove_all(path_); }
    [[nodiscard]] const std::filesystem::path& path() const { return path_; }

private:
    std::filesystem::path path_;
};

std::string read(const std::filesystem::path& path) {
    std::ifstream file(path);
    std::stringstream text;
    text << file.rdbuf();
    return text.str();
}

}  // namespace

TEST(SweepStepLine, ShowsTheLevelItsMetricsAndWhetherItPassed) {
    SweepResult r = knee_at_two();
    r.steps.resize(2);
    EXPECT_EQ(report::format_sweep_step(r, base_config()),
              "sweep [2/4] concurrency 2: 20.00 req/s, 200.0 tok/s, TTFT p99 45.0ms, TPOT p50 "
              "9.0ms, goodput 95.0% -> passed\n");
}

TEST(SweepStepLine, ShowsTheGainWithoutAnSloAndTheReasonWhenNotPassing) {
    SweepResult r = knee_at_two();
    r.basis = KneeBasis::Throughput;
    const std::string line = report::format_sweep_step(r, base_config(false));
    EXPECT_NE(line.find("tok/s gain +5.0% -> gain < 5%"), std::string::npos) << line;
    r.basis = KneeBasis::Slo;
    EXPECT_NE(report::format_sweep_step(r, base_config()).find("goodput 50.0% -> goodput < 90%"),
              std::string::npos);
}

TEST(SweepStepLine, NotesAbortsSaturationCachedPromptsAndEstimates) {
    SweepResult r = knee_at_two();
    auto& s = r.steps.back().summary;
    s.abort_reason = "no sign of life";
    s.schedule_delay.count = 5;
    s.schedule_delay.p50 = 3ms;
    s.cached_prompt_share = 0.95;
    s.tokens_estimated = true;
    const std::string line = report::format_sweep_step(r, base_config());
    EXPECT_NE(line.find("-> aborted\n"), std::string::npos) << line;
    EXPECT_NE(line.find("note: aborted: no sign of life"), std::string::npos);
    EXPECT_NE(line.find("client saturated"), std::string::npos);
    EXPECT_NE(line.find("prompt cache"), std::string::npos);
    EXPECT_NE(line.find("estimated"), std::string::npos);
}

TEST(SweepTable, MarksTheKneeAndPeakAndSaysWhereTheLimitIs) {
    const std::string table = report::format_sweep_table(knee_at_two(), base_config());
    EXPECT_NE(table.find("criterion: goodput >= 90% against the SLOs"), std::string::npos);
    EXPECT_NE(table.find("passed  <- knee\n"), std::string::npos) << table;
    EXPECT_NE(table.find("goodput < 90%  <- peak tok/s\n"), std::string::npos) << table;
    EXPECT_NE(table.find("not run: 8\n"), std::string::npos) << table;
    EXPECT_NE(table.find("stopped: below_goodput\n"), std::string::npos);
    EXPECT_NE(table.find("knee: concurrency 2 (goodput 95.0% >= 90%)\n"), std::string::npos);
    EXPECT_NE(table.find("the limit is between 2 and 4: a sweep measures only the listed levels"),
              std::string::npos)
        << table;
    EXPECT_NE(table.find("peak throughput: concurrency 4 (210.0 tok/s)"), std::string::npos);
    EXPECT_NE(table.find("5.0%"), std::string::npos);  // the error rate column
}

TEST(SweepTable, EveryLevelPassingIsReportedAsNoKneeFound) {
    SweepResult r = knee_at_two();
    r.steps.back().summary.goodput = 1.0;
    r.steps.back().passed = true;
    r.levels.resize(3);
    r.stop = SweepStop::Completed;
    engine::conclude(r);
    const std::string table = report::format_sweep_table(r, base_config());
    EXPECT_NE(table.find("no knee found: every level met the SLO (highest tested: 4); rerun with "
                         "higher levels\n"),
              std::string::npos)
        << table;
    EXPECT_EQ(table.find("<- knee"), std::string::npos);

    r.basis = KneeBasis::Throughput;
    EXPECT_NE(report::format_sweep_table(r, base_config(false))
                  .find("no knee found: output tok/s still grew by >= 5% at every level "
                        "(highest tested: 4)"),
              std::string::npos);
}

TEST(SweepTable, ThroughputKneeAndTheCriterionLine) {
    SweepResult r = knee_at_two();
    r.basis = KneeBasis::Throughput;
    engine::conclude(r);
    const std::string table = report::format_sweep_table(r, base_config(false));
    EXPECT_NE(table.find("criterion: output tok/s grows by >= 5% per level (no SLO set)"),
              std::string::npos);
    EXPECT_NE(table.find("throughput knee: concurrency 2 (the last level that raised output "
                         "tok/s by >= 5%)"),
              std::string::npos)
        << table;
    EXPECT_NE(table.find("    gain  result"), std::string::npos) << table;
}

TEST(SweepTable, ExplainsEachWayToEndWithoutAKnee) {
    SweepResult r = knee_at_two();
    r.steps.resize(1);
    r.steps[0].passed = false;
    r.steps[0].summary.goodput = 0.1;
    engine::conclude(r);
    EXPECT_NE(report::format_sweep_table(r, base_config())
                  .find("no knee: already the lowest level (concurrency 1) missed the SLO"),
              std::string::npos);

    r.stop = SweepStop::StartupFailed;
    const std::string startup = report::format_sweep_table(r, base_config());
    EXPECT_NE(startup.find("            2 could not start\n"), std::string::npos) << startup;
    EXPECT_NE(startup.find("not run: 4, 8"), std::string::npos);
    EXPECT_NE(startup.find("no knee: concurrency 2 could not start"), std::string::npos);

    r.stop = SweepStop::Aborted;
    r.stop_detail = "server gone";
    EXPECT_NE(report::format_sweep_table(r, base_config())
                  .find("no knee: concurrency 1 was aborted: server gone"),
              std::string::npos);

    r.stop = SweepStop::AllFailed;
    EXPECT_NE(report::format_sweep_table(r, base_config())
                  .find("no knee: no request succeeded at concurrency 1"),
              std::string::npos);

    r.basis = KneeBasis::None;
    EXPECT_NE(report::format_sweep_table(r, base_config(false))
                  .find("no knee: no SLO is set and --sweep-plateau is 0"),
              std::string::npos);
}

TEST(SweepTable, AnAbortedOrAllFailedSweepOf404sGetsTheUrlAndModelHint) {
    SweepResult r = knee_at_two();
    r.steps.resize(1);
    r.steps[0].passed = false;
    auto& s = r.steps[0].summary;
    s.succeeded = 0;
    s.errors_by_kind = {{ErrorKind::HttpError, 20}};
    s.http_errors_by_status = {{404, 20}};
    RunConfig base = base_config();
    base.url = "http://host:8000";
    for (const SweepStop stop : {SweepStop::Aborted, SweepStop::AllFailed}) {
        r.stop = stop;
        engine::conclude(r);
        const std::string table = report::format_sweep_table(r, base);
        EXPECT_NE(table.find("hint: the server answered HTTP 404"), std::string::npos) << table;
        EXPECT_NE(table.find("GET http://host:8000/models"), std::string::npos) << table;
    }

    s.http_errors_by_status = {{500, 20}};
    const std::string table = report::format_sweep_table(r, base);
    EXPECT_EQ(table.find("hint:"), std::string::npos) << table;
}

TEST(SweepTable, ASaturatedOpenLoopClientIsAdvisedToUsePreciseTimersOnlyOnMacOs) {
    SweepResult r = knee_at_two();
    r.steps.resize(1);
    r.steps[0].summary.schedule_delay.count = 5;
    r.steps[0].summary.schedule_delay.p50 = std::chrono::microseconds(1200);
    r.stop = SweepStop::ClientSaturated;
    engine::conclude(r);
    RunConfig base = base_config();
    base.mode = LoadMode::Poisson;
    const std::string other_remedies =
        "add --workers, sweep lower --rate levels, stop other processes competing for the CPU, or "
        "run tokstress on another machine";

    EXPECT_NE(report::format_sweep_table(r, base, Platform::MacOs)
                  .find("could not keep up at rate 1 (requests were sent late: schedule delay p50 "
                        "1.20ms), so the server's limit was not reached; rerun with "
                        "--precise-timers (macOS timers wake about 1 ms late), add --workers, or "
                        "sweep lower --rate levels\n"),
              std::string::npos);
    const std::string linux_table = report::format_sweep_table(r, base, Platform::Linux);
    EXPECT_EQ(linux_table.find("--precise-timers"), std::string::npos) << linux_table;
    EXPECT_NE(linux_table.find(other_remedies), std::string::npos) << linux_table;

    base.precise_timers = true;  // already on: the other remedies on both platforms
    for (const Platform platform : {Platform::MacOs, Platform::Linux}) {
        const std::string table = report::format_sweep_table(r, base, platform);
        EXPECT_EQ(table.find("rerun with --precise-timers"), std::string::npos) << table;
        EXPECT_NE(table.find(other_remedies), std::string::npos) << table;
    }
}

TEST(SweepTable, ASaturatedClientsCauseDecidesTheRemedy) {
    SweepResult r = knee_at_two();
    r.steps.resize(1);
    r.stop = SweepStop::ClientSaturated;
    auto& s = r.steps[0].summary;
    s.worst_worker_blocked_share = 0.121;
    RunConfig base = base_config();
    base.mode = LoadMode::Poisson;
    const std::string preparation = "request preparation blocked a worker for 12.1% of the run";
    const std::string shorter = "add --workers or use shorter prompts\n";

    for (const KneeBasis basis : {KneeBasis::Slo, KneeBasis::Throughput, KneeBasis::None}) {
        r.basis = basis;
        engine::conclude(r);
        const std::string table = report::format_sweep_table(r, base, Platform::MacOs);
        EXPECT_NE(table.find("no knee: tokstress could not keep up at rate 1 (" + preparation +
                             "), so the server's limit was not reached; " + shorter),
                  std::string::npos)
            << table;
        EXPECT_EQ(table.find("sent late"), std::string::npos) << table;
    }
    EXPECT_NE(report::format_sweep_step(r, base).find("note: client saturated (" + preparation +
                                                      "): this level measures the client"),
              std::string::npos);

    // Both: both causes and one list of remedies, and the late sends are not blamed on macOS
    // timers.
    s.schedule_delay.count = 5;
    s.schedule_delay.p50 = 3ms;
    const std::string both = report::format_sweep_table(r, base, Platform::MacOs);
    EXPECT_NE(both.find("no knee: tokstress could not keep up at rate 1, so the server's limit was "
                        "not reached. Causes: late sends (schedule delay p50 3.00 ms), request "
                        "preparation (a worker blocked for 12.1% of the run). Try: more --workers, "
                        "sweeping lower --rate levels, shorter prompts, fewer other processes "
                        "competing for the CPU, running tokstress on another machine.\n"),
              std::string::npos)
        << both;
    EXPECT_EQ(both.find("--precise-timers"), std::string::npos) << both;
    EXPECT_NE(report::format_sweep_step(r, base).find(
                  "  note: client saturated: this level measures the client, not the server. "
                  "Causes: late sends (schedule delay p50 3.00 ms), request preparation (a worker "
                  "blocked for 12.1% of the run).\n"),
              std::string::npos);

    // Waiting to connect is a cause of its own, not a late send.
    s.schedule_delay.count = 0;
    s.worst_worker_blocked_share = 0.0;
    s.connect_turn_wait.count = 5;
    s.connect_turn_wait.p50 = 2ms;
    const std::string connecting = report::format_sweep_table(r, base);
    EXPECT_NE(connecting.find("(requests waited for their turn to connect: p50 2.00ms), so the "
                              "server's limit was not reached; raise --connect-concurrency"),
              std::string::npos)
        << connecting;
}

namespace {

/// The remedies after "Try: ", up to the end of that sentence.
std::vector<std::string> remedies_in(const std::string& text) {
    const auto start = text.find("Try: ");
    if (start == std::string::npos) {
        return {};
    }
    const auto end = text.find(".\n", start);
    std::vector<std::string> out;
    std::stringstream list(text.substr(start + 5, end - start - 5));
    for (std::string item; std::getline(list, item, ',');) {
        out.push_back(item.substr(item.find_first_not_of(' ')));
    }
    return out;
}

std::size_t count_of(const std::string& text, const std::string& what) {
    std::size_t n = 0;
    for (auto at = text.find(what); at != std::string::npos; at = text.find(what, at + 1)) {
        ++n;
    }
    return n;
}

}  // namespace

TEST(SweepTable, SeveralCausesListEachRemedyOnce) {
    SweepResult r = knee_at_two();
    r.steps.resize(1);
    r.stop = SweepStop::ClientSaturated;
    auto& s = r.steps[0].summary;
    s.schedule_delay.count = 5;
    s.schedule_delay.p50 = 3ms;
    s.connect_turn_wait.count = 5;
    s.connect_turn_wait.p50 = 2ms;
    RunConfig base = base_config();
    base.mode = LoadMode::Poisson;
    engine::conclude(r);

    // Late sends and waiting to connect both call for a lower load: listed once. Without
    // preparation as a cause, --precise-timers is suggested on macOS.
    const std::string two = report::format_sweep_table(r, base, Platform::MacOs);
    EXPECT_NE(two.find("Causes: late sends (schedule delay p50 3.00 ms), waiting to connect (p50 "
                       "2.00 ms for a turn). Try: more --workers, --precise-timers (macOS timers "
                       "wake about 1 ms late), sweeping lower --rate levels, a higher "
                       "--connect-concurrency.\n"),
              std::string::npos)
        << two;

    s.worst_worker_blocked_share = 0.05;  // all three: --workers is wanted by two of them
    const std::string three = report::format_sweep_table(r, base, Platform::MacOs);
    const auto remedies = remedies_in(three);
    ASSERT_FALSE(remedies.empty()) << three;
    EXPECT_EQ(remedies.front(), "more --workers") << "first, always";
    for (const auto& remedy : remedies) {
        EXPECT_EQ(std::count(remedies.begin(), remedies.end(), remedy), 1) << remedy;
    }
    EXPECT_EQ(count_of(three, "--workers"), 1U) << three;
    EXPECT_EQ(count_of(three, "lower --rate"), 1U) << three;
    EXPECT_EQ(three.find("--precise-timers"), std::string::npos) << "preparation explains it";
}

TEST(SweepFiles, JsonHasTheDocumentedFieldsAndEachStepsSummaryJson) {
    const TempDir dir;
    RunConfig base = base_config();
    base.output_dir = dir.path().string();
    base.extra_body = R"({"a":1})";
    const SweepResult r = knee_at_two();
    report::write_sweep_files(r, base);

    const auto doc = nlohmann::json::parse(read(dir.path() / "sweep.json"));
    EXPECT_EQ(doc["schema_version"], 1);
    EXPECT_EQ(doc["mode"], "closed_loop");
    EXPECT_EQ(doc["level_name"], "concurrency");
    EXPECT_EQ(doc["levels"], nlohmann::json({1.0, 2.0, 4.0, 8.0}));
    EXPECT_EQ(doc["knee_basis"], "slo");
    EXPECT_EQ(doc["min_goodput"], 0.9);
    EXPECT_TRUE(doc["plateau"].is_null());
    EXPECT_EQ(doc["stop_reason"], "below_goodput");
    EXPECT_TRUE(doc["stop_detail"].is_null());
    EXPECT_EQ(doc["knee"], nlohmann::json({{"step", 2}, {"level", 2.0}}));
    EXPECT_EQ(doc["next_level"], 4.0);
    EXPECT_EQ(doc["all_passed"], false);
    EXPECT_EQ(doc["peak_throughput"], nlohmann::json({{"step", 3}, {"level", 4.0}}));
    ASSERT_EQ(doc["steps"].size(), 3U);
    EXPECT_EQ(doc["steps"][1]["step"], 2);
    EXPECT_EQ(doc["steps"][1]["output_dir"], "out/step-02-c2");
    EXPECT_EQ(doc["steps"][2]["passed"], false);

    // Each step's summary is exactly what its summary.json holds.
    report::JsonSummaryReporter reporter;
    RunConfig step_cfg = base;
    step_cfg.output_dir = (dir.path() / "step").string();
    reporter.on_run_start(step_cfg);
    reporter.on_finish(r.steps[1].summary, {});
    EXPECT_EQ(doc["steps"][1]["summary"],
              nlohmann::json::parse(read(dir.path() / "step" / "summary.json")));
}

TEST(SweepFiles, JsonWithoutAKneeOrSlo) {
    const TempDir dir;
    RunConfig base = base_config(false);
    base.output_dir = dir.path().string();
    base.mode = LoadMode::Poisson;
    SweepResult r = knee_at_two();
    r.basis = KneeBasis::None;
    r.stop = SweepStop::Aborted;
    r.stop_detail = "gone";
    engine::conclude(r);
    report::write_sweep_files(r, base);
    const auto doc = nlohmann::json::parse(read(dir.path() / "sweep.json"));
    EXPECT_EQ(doc["mode"], "poisson");
    EXPECT_EQ(doc["level_name"], "rate");
    EXPECT_TRUE(doc["knee_basis"].is_null());
    EXPECT_TRUE(doc["min_goodput"].is_null());
    EXPECT_TRUE(doc["plateau"].is_null());
    EXPECT_TRUE(doc["knee"].is_null());
    EXPECT_TRUE(doc["next_level"].is_null());
    EXPECT_EQ(doc["stop_detail"], "gone");
}

TEST(SweepFiles, CsvHasOneRowPerStepWithEmptyFieldsForNotApplicable) {
    const TempDir dir;
    RunConfig base = base_config();
    base.output_dir = dir.path().string();
    SweepResult r = knee_at_two();
    r.steps[0].summary.goodput.reset();
    report::write_sweep_files(r, base);
    std::istringstream csv(read(dir.path() / "sweep.csv"));
    std::string line;
    std::getline(csv, line);
    EXPECT_EQ(line,
              "step,level,successful_requests_per_s,output_tokens_per_s,ttft_p50_ms,ttft_p99_ms,"
              "tpot_p50_ms,itl_p99_ms,e2e_p50_ms,error_rate,goodput,client_saturated,passed,"
              "output_dir");
    std::getline(csv, line);
    EXPECT_EQ(line, "1,1,10,100,40,45,9,,,0.05,,0,1,out/step-01-c1");
    std::getline(csv, line);
    EXPECT_EQ(line, "2,2,20,200,40,45,9,,,0.05,0.95,0,1,out/step-02-c2");
    std::getline(csv, line);
    EXPECT_EQ(line, "3,4,21,210,40,45,9,,,0.05,0.5,0,0,\"out/step,03-c4\"");  // quoted
    EXPECT_FALSE(std::getline(csv, line));
}

TEST(SweepFiles, AnUnwritableDirectoryThrows) {
    RunConfig base = base_config();
    base.output_dir = "/dev/null/sweep";
    EXPECT_ANY_THROW(report::write_sweep_files(knee_at_two(), base));
}
