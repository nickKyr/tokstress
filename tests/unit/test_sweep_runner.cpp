#include <gtest/gtest.h>

#include <chrono>
#include <cmath>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

#include "tokstress/config.hpp"
#include "tokstress/engine/engine.hpp"
#include "tokstress/engine/sweep_runner.hpp"

// The sweep's logic without a server: level parsing and validation, step configurations, stop
// rules, the knee and the exit code, with a fake RunStep that returns canned summaries.

using namespace tokstress;
using namespace std::chrono_literals;
using engine::KneeBasis;
using engine::SweepResult;
using engine::SweepStop;

namespace {

std::vector<double> levels_of(std::string_view spec, LoadMode mode = LoadMode::ClosedLoop) {
    auto parsed = parse_sweep_levels(spec, mode);
    if (const auto* error = std::get_if<std::string>(&parsed)) {
        ADD_FAILURE() << spec << ": " << *error;
        return {};
    }
    return std::get<std::vector<double>>(parsed);
}

std::string error_of(std::string_view spec, LoadMode mode = LoadMode::ClosedLoop) {
    auto parsed = parse_sweep_levels(spec, mode);
    if (const auto* error = std::get_if<std::string>(&parsed)) {
        return *error;
    }
    ADD_FAILURE() << spec << " was accepted";
    return {};
}

RunConfig sweep_config(const std::string& levels, bool slo = true) {
    RunConfig cfg;
    cfg.url = "http://localhost:8000/v1";
    cfg.model = "m";
    cfg.output_dir = "out";
    cfg.seed = 100;
    cfg.sweep.levels = levels;
    if (slo) {
        cfg.slo.ttft = 500ms;
    }
    return cfg;
}

/// A valid step: every request succeeded.
stats::RunSummary step(double tokens_per_s, std::optional<double> goodput = std::nullopt) {
    stats::RunSummary s;
    s.total_requests = 10;
    s.succeeded = 10;
    s.output_tokens_per_s = tokens_per_s;
    s.requests_per_s = tokens_per_s / 10.0;
    s.goodput = goodput;
    return s;
}

stats::RunSummary aborted() {
    stats::RunSummary s = step(0.0, 0.0);
    s.abort_reason = "no sign of life for 10s";
    return s;
}

stats::RunSummary all_failed() {
    stats::RunSummary s = step(0.0, 0.0);
    s.succeeded = 0;
    s.errors_by_kind[ErrorKind::HttpError] = 10;
    return s;
}

stats::RunSummary saturated(double tokens_per_s, double goodput) {
    stats::RunSummary s = step(tokens_per_s, goodput);
    s.schedule_delay.count = 10;
    s.schedule_delay.p50 = 5ms;
    return s;
}

/// Runs a sweep whose step `i` returns `summaries[i]`; `seen` collects the step configurations.
SweepResult run(const RunConfig& base, const std::vector<stats::RunSummary>& summaries,
                std::vector<RunConfig>* seen = nullptr) {
    engine::SweepRunner runner(base, [&](const RunConfig& cfg, const engine::StepInfo& info) {
        if (seen != nullptr) {
            seen->push_back(cfg);
        }
        if (info.index >= summaries.size()) {
            ADD_FAILURE() << "ran level " << info.level << ", which should not have run";
            return step(0.0);
        }
        return summaries[info.index];
    });
    return runner.run();
}

}  // namespace

// ------------------------------------------------------------------ levels

TEST(SweepLevels, ExplicitListsAreKeptAsGiven) {
    EXPECT_EQ(levels_of("1, 4,16"), (std::vector<double>{1, 4, 16}));
    EXPECT_EQ(levels_of("0.5,1.5", LoadMode::Poisson), (std::vector<double>{0.5, 1.5}));
    EXPECT_EQ(levels_of("7"), (std::vector<double>{7}));
}

TEST(SweepLevels, DoublingRangeIncludesBothEnds) {
    const auto levels = levels_of("1:1024:x2");
    ASSERT_EQ(levels.size(), 11U);
    EXPECT_EQ(levels.front(), 1);
    EXPECT_EQ(levels[5], 32);
    EXPECT_EQ(levels.back(), 1024);
}

TEST(SweepLevels, RangeStopsAtTheLastValueNotAboveTheEnd) {
    EXPECT_EQ(levels_of("1:1000:x2").back(), 512);
    EXPECT_EQ(levels_of("2:9:+2"), (std::vector<double>{2, 4, 6, 8}));
}

TEST(SweepLevels, AdditiveRateRangesHaveNoFloatingPointNoise) {
    EXPECT_EQ(levels_of("0.1:0.5:+0.1", LoadMode::Poisson),
              (std::vector<double>{0.1, 0.2, 0.3, 0.4, 0.5}));
    EXPECT_EQ(levels_of("2:10:+2", LoadMode::ConstantRate), (std::vector<double>{2, 4, 6, 8, 10}));
}

TEST(SweepLevels, ClosedLoopRangesAreRoundedToWholeNumbersWithoutDuplicates) {
    EXPECT_EQ(levels_of("1:10:x1.5"), (std::vector<double>{1, 2, 3, 5, 8}));
    EXPECT_EQ(levels_of("1:10:x1.5", LoadMode::Poisson).size(), 6U);  // 1 .. 7.59, unrounded
}

TEST(SweepLevels, BadSpecsSayWhatIsWrong) {
    EXPECT_EQ(error_of(""), "no levels");
    EXPECT_EQ(error_of("a,4"), "'a' is not a number");
    EXPECT_EQ(error_of("1,,4"), "'' is not a number");
    EXPECT_EQ(error_of("4,2"), "levels must increase: 2 after 4");
    EXPECT_EQ(error_of("1,1"), "levels must increase: 1 after 1");
    EXPECT_EQ(error_of("0,1"), "levels must be > 0, not 0");
    EXPECT_EQ(error_of("1.5,2"), "closed-loop levels are concurrencies, so whole numbers: not 1.5");
    EXPECT_NE(error_of("1:10").find("start:end:xFACTOR"), std::string::npos);
    EXPECT_NE(error_of("1:10:2").find("start:end:xFACTOR"), std::string::npos);
    EXPECT_NE(error_of("1:10:xy").find("start:end:xFACTOR"), std::string::npos);
    EXPECT_EQ(error_of("1:10:x1"), "the factor must be > 1");
    EXPECT_EQ(error_of("1:10:+0"), "the step must be > 0");
    EXPECT_EQ(error_of("10:1:x2"), "the range must end at or above its start");
    EXPECT_EQ(error_of("0:10:x2", LoadMode::Poisson), "the range must start above 0");
    EXPECT_EQ(error_of("0.5:4:x2"),
              "closed-loop levels are concurrencies: the range must start at 1 or more");
}

TEST(SweepLevels, NanInfinityZeroAndNegativeLevelsAreRejected) {
    for (const auto mode : {LoadMode::ClosedLoop, LoadMode::Poisson}) {
        SCOPED_TRACE(static_cast<int>(mode));
        // In a list.
        EXPECT_EQ(error_of("nan,2", mode), "'nan' is not a number");
        EXPECT_EQ(error_of("1,inf", mode), "'inf' is not a number");
        EXPECT_EQ(error_of("1,-inf", mode), "'-inf' is not a number");
        EXPECT_EQ(error_of("0,1", mode), "levels must be > 0, not 0");
        EXPECT_EQ(error_of("-1,2", mode), "levels must be > 0, not -1");
        // In a range: its start, end and step.
        EXPECT_NE(error_of("nan:4:x2", mode).find("start:end:xFACTOR"), std::string::npos);
        EXPECT_NE(error_of("1:inf:x2", mode).find("start:end:xFACTOR"), std::string::npos);
        EXPECT_NE(error_of("1:4:xinf", mode).find("start:end:xFACTOR"), std::string::npos);
        EXPECT_NE(error_of("1:4:+nan", mode).find("start:end:xFACTOR"), std::string::npos);
        EXPECT_EQ(error_of("0:4:x2", mode), "the range must start above 0");
        EXPECT_EQ(error_of("-2:4:+1", mode), "the range must start above 0");
        EXPECT_EQ(error_of("1:4:+-1", mode), "the step must be > 0");
        EXPECT_EQ(error_of("1:4:x0", mode), "the factor must be > 1");
    }
}

TEST(SweepLevels, ARangeThatOverflowsToInfinityIsRejected) {
    // An end at the top of the double range: its tolerance overflows, so nothing stops the values
    // before they do.
    for (const char* spec :
         {"1:1.7976931348623157e308:x1e300", "1e308:1.7976931348623157e308:+5e307"}) {
        EXPECT_EQ(error_of(spec, LoadMode::Poisson),
                  "the range reaches a level too large to be a number")
            << spec;
    }
}

TEST(SweepLevels, HugeButFiniteRangesStayFinite) {
    // These used to give an infinite level: rounding to 9 decimals multiplied by 1e9 and
    // overflowed. Where it would, the value is kept as it is.
    EXPECT_EQ(levels_of("1:1.7e308:x1e300", LoadMode::Poisson), (std::vector<double>{1, 1e300}));
    const auto levels = levels_of("1e300:1e301:+1e300", LoadMode::Poisson);
    ASSERT_EQ(levels.size(), 10U);
    for (const double level : levels) {
        EXPECT_TRUE(std::isfinite(level)) << level;
    }
}

TEST(SweepLevels, AtMostAHundredLevels) {
    EXPECT_EQ(levels_of("1:100:+1").size(), 100U);
    EXPECT_EQ(error_of("1:101:+1"), "more than 100 levels");
    std::string list = "1";
    for (int i = 2; i <= 101; ++i) {
        list += "," + std::to_string(i);
    }
    EXPECT_EQ(error_of(list), "more than 100 levels");
    // Rounds to the same few levels for a long time: an error, not a hang.
    EXPECT_EQ(error_of("1:1000000:x1.000001"), "more than 100 levels");
}

TEST(FormatLevel, NoTrailingZeros) {
    EXPECT_EQ(format_level(16), "16");
    EXPECT_EQ(format_level(2.5), "2.5");
    EXPECT_EQ(format_level(0.1), "0.1");
    EXPECT_EQ(format_level(1024), "1024");
}

TEST(SweepValidate, ReportsBadLevelsAndThresholds) {
    RunConfig cfg = sweep_config("4,2");
    cfg.sweep.min_goodput = 0.0;
    cfg.sweep.plateau = -0.1;
    const auto problems = validate(cfg);
    ASSERT_EQ(problems.size(), 3U);
    EXPECT_EQ(problems[0], "--sweep: levels must increase: 2 after 4");
    EXPECT_EQ(problems[1], "--sweep-min-goodput must be > 0 and <= 1");
    EXPECT_EQ(problems[2], "--sweep-plateau must be a finite number >= 0");
    cfg.sweep.min_goodput = 1.5;
    EXPECT_EQ(validate(cfg)[1], "--sweep-min-goodput must be > 0 and <= 1");
}

TEST(SweepValidate, LevelsReplaceConcurrencyAndRate) {
    RunConfig cfg = sweep_config("2:10:+2");
    cfg.mode = LoadMode::Poisson;
    cfg.rate_per_s = 0.0;  // not needed: each level sets it
    EXPECT_TRUE(validate(cfg).empty());
    cfg.sweep.levels.clear();
    EXPECT_EQ(validate(cfg).size(), 1U);
    cfg = sweep_config("1.5");  // the same spec means a concurrency in closed loop
    EXPECT_EQ(validate(cfg).size(), 1U);
}

// ------------------------------------------------------------------ step configuration

TEST(StepConfig, SetsTheLevelSeedAndDirectoryAndClearsTheSweep) {
    const RunConfig base = sweep_config("1:8:x2");
    const std::vector<double> levels = {1, 2, 4, 8};
    const RunConfig cfg = engine::step_config(base, levels, 2);
    EXPECT_EQ(cfg.concurrency, 4U);
    EXPECT_EQ(cfg.seed, 102U);
    EXPECT_EQ(cfg.output_dir, (std::filesystem::path("out") / "step-03-c4").string());
    EXPECT_FALSE(cfg.sweep.enabled());
    // Everything else is the base's.
    RunConfig expected = base;
    expected.concurrency = 4;
    expected.seed = 102;
    expected.output_dir = cfg.output_dir;
    expected.sweep.levels.clear();
    EXPECT_EQ(cfg, expected);
}

TEST(StepConfig, OpenLoopSetsTheRateAndWideSweepsPadToThreeDigits) {
    RunConfig base = sweep_config("0.5:50:+0.5");
    base.mode = LoadMode::Poisson;
    const auto levels = engine::sweep_levels(base);
    ASSERT_EQ(levels.size(), 100U);
    const RunConfig cfg = engine::step_config(base, levels, 0);
    EXPECT_EQ(cfg.rate_per_s, 0.5);
    EXPECT_EQ(cfg.output_dir, (std::filesystem::path("out") / "step-001-r0.5").string());
}

TEST(StepConfig, NoSeedStaysUnset) {
    RunConfig base = sweep_config("1,2");
    base.seed.reset();
    const std::vector<double> levels = {1, 2};
    EXPECT_FALSE(engine::step_config(base, levels, 1).seed.has_value());
}

TEST(KneeBasis, SloElseThroughputUnlessThePlateauIsOff) {
    RunConfig cfg = sweep_config("1,2");
    EXPECT_EQ(engine::knee_basis(cfg), KneeBasis::Slo);
    cfg.slo = {};
    EXPECT_EQ(engine::knee_basis(cfg), KneeBasis::Throughput);
    cfg.sweep.plateau = 0.0;
    EXPECT_EQ(engine::knee_basis(cfg), KneeBasis::None);
}

// ------------------------------------------------------------------ the runner

TEST(SweepRunner, RunsEachLevelInOrderWithItsOwnConfiguration) {
    std::vector<RunConfig> seen;
    const auto result =
        run(sweep_config("1:4:x2"), {step(10, 1.0), step(20, 1.0), step(40, 1.0)}, &seen);
    ASSERT_EQ(seen.size(), 3U);
    for (std::size_t i = 0; i < seen.size(); ++i) {
        EXPECT_EQ(seen[i].concurrency, 1U << i);
        EXPECT_EQ(seen[i].seed, 100U + i);
        EXPECT_EQ(result.steps[i].output_dir, seen[i].output_dir);
        EXPECT_EQ(result.steps[i].level, static_cast<double>(1U << i));
    }
    EXPECT_EQ(result.levels, (std::vector<double>{1, 2, 4}));
}

TEST(SweepRunner, StopsBelowTheGoodputThresholdWithTheStepBeforeAsKnee) {
    const auto result =
        run(sweep_config("1:16:x2"), {step(10, 1.0), step(20, 1.0), step(40, 0.95), step(41, 0.5)});
    EXPECT_EQ(result.stop, SweepStop::BelowGoodput);
    EXPECT_EQ(result.steps.size(), 4U);  // 16 never ran
    EXPECT_EQ(result.basis, KneeBasis::Slo);
    EXPECT_EQ(result.knee, 2U);
    EXPECT_FALSE(result.all_passed);
    EXPECT_EQ(result.peak_throughput, 3U);
    EXPECT_FALSE(result.failed());
    EXPECT_TRUE(result.steps[2].passed);
    EXPECT_FALSE(result.steps[3].passed);
}

TEST(SweepRunner, ExactlyTheThresholdPasses) {
    const auto result = run(sweep_config("1,2"), {step(10, 0.9), step(20, 0.89)});
    EXPECT_EQ(result.knee, 0U);
}

TEST(SweepRunner, EveryLevelPassingIsNoKnee) {
    const auto result = run(sweep_config("1,2,4"), {step(10, 1.0), step(20, 1.0), step(40, 1.0)});
    EXPECT_EQ(result.stop, SweepStop::Completed);
    EXPECT_FALSE(result.knee.has_value());
    EXPECT_TRUE(result.all_passed);
    EXPECT_FALSE(result.failed());
}

TEST(SweepRunner, MissingTheSloAtTheFirstLevelHasNoKneeAndFails) {
    const auto result = run(sweep_config("1,2,4"), {step(10, 0.2)});
    EXPECT_EQ(result.stop, SweepStop::BelowGoodput);
    EXPECT_FALSE(result.knee.has_value());
    EXPECT_FALSE(result.all_passed);
    EXPECT_TRUE(result.failed());
}

TEST(SweepRunner, AnAbortAfterAPassingLevelIsPastTheKnee) {
    const auto result = run(sweep_config("1,2,4,8"), {step(10, 1.0), step(20, 1.0), aborted()});
    EXPECT_EQ(result.stop, SweepStop::Aborted);
    EXPECT_EQ(result.stop_detail, "no sign of life for 10s");
    EXPECT_EQ(result.knee, 1U);
    EXPECT_FALSE(result.failed());
}

TEST(SweepRunner, AnAbortAtTheFirstLevelFails) {
    const auto result = run(sweep_config("1,2"), {aborted()});
    EXPECT_EQ(result.stop, SweepStop::Aborted);
    EXPECT_FALSE(result.knee.has_value());
    EXPECT_TRUE(result.failed());
}

TEST(SweepRunner, EveryRequestFailingAfterAPassingLevelIsPastTheKnee) {
    const auto result = run(sweep_config("1,2,4"), {step(10, 1.0), all_failed()});
    EXPECT_EQ(result.stop, SweepStop::AllFailed);
    EXPECT_EQ(result.knee, 0U);
    EXPECT_FALSE(result.failed());
    EXPECT_TRUE(run(sweep_config("1,2"), {all_failed()}).failed());
}

TEST(SweepRunner, AStepThatCannotStartEndsTheSweepAndFailsIt) {
    std::size_t calls = 0;
    engine::SweepRunner runner(sweep_config("1,2,4"),
                               [&](const RunConfig& /*cfg*/, const engine::StepInfo& info) {
                                   ++calls;
                                   if (info.index == 1) {
                                       throw engine::StartupError("cannot connect");
                                   }
                                   return step(10, 1.0);
                               });
    const auto result = runner.run();
    EXPECT_EQ(calls, 2U);
    EXPECT_EQ(result.stop, SweepStop::StartupFailed);
    EXPECT_EQ(result.stop_detail, "cannot connect");
    ASSERT_EQ(result.steps.size(), 1U);  // the earlier step is kept
    EXPECT_FALSE(result.knee.has_value());
    EXPECT_TRUE(result.failed());
}

TEST(SweepRunner, ASaturatedClientEndsTheSweepWithoutAKnee) {
    const auto result = run(sweep_config("1,2,4"), {step(10, 1.0), saturated(50, 1.0)});
    EXPECT_EQ(result.stop, SweepStop::ClientSaturated);
    EXPECT_FALSE(result.knee.has_value());
    EXPECT_FALSE(result.steps[1].passed);
    EXPECT_EQ(result.peak_throughput, 0U);  // the saturated step's tok/s does not count
    EXPECT_FALSE(result.failed());          // the first level passed
    EXPECT_TRUE(run(sweep_config("1,2"), {saturated(10, 1.0)}).failed());
}

TEST(SweepRunner, AWorkerBlockedByRequestPreparationSaturatesTheClient) {
    auto blocked = step(50, 1.0);
    blocked.worst_worker_blocked_share = 0.02;
    const auto result = run(sweep_config("1,2,4"), {step(10, 1.0), blocked});
    EXPECT_EQ(result.stop, SweepStop::ClientSaturated);
    EXPECT_EQ(result.steps.size(), 2U);
    EXPECT_FALSE(result.steps[1].passed);
    EXPECT_FALSE(result.knee.has_value());
}

TEST(SweepRunner, WithoutAnSloTheKneeIsWhereThroughputStopsGrowing) {
    const auto result =
        run(sweep_config("1:16:x2", /*slo=*/false), {step(100), step(190), step(195)});
    EXPECT_EQ(result.basis, KneeBasis::Throughput);
    EXPECT_EQ(result.stop, SweepStop::Plateau);
    EXPECT_EQ(result.knee, 1U);  // 195 is less than 5% above 190
    EXPECT_EQ(result.peak_throughput, 2U);
    EXPECT_FALSE(result.failed());
}

TEST(SweepRunner, FallingThroughputIsAPlateauToo) {
    const auto result = run(sweep_config("1,2,4", false), {step(100), step(80)});
    EXPECT_EQ(result.stop, SweepStop::Plateau);
    EXPECT_EQ(result.knee, 0U);
}

TEST(SweepRunner, ThroughputStillGrowingAtEveryLevelIsNoKnee) {
    const auto result = run(sweep_config("1,2,4", false), {step(100), step(200), step(300)});
    EXPECT_EQ(result.stop, SweepStop::Completed);
    EXPECT_FALSE(result.knee.has_value());
    EXPECT_TRUE(result.all_passed);
}

TEST(SweepRunner, ThePlateauSetsTheThreshold) {
    RunConfig base = sweep_config("1,2,4", false);
    base.sweep.plateau = 0.5;
    const auto result = run(base, {step(100), step(160), step(200)});
    EXPECT_EQ(result.stop, SweepStop::Plateau);  // +25% < 50%
    EXPECT_EQ(result.knee, 1U);
}

TEST(SweepRunner, WithoutACriterionEveryLevelRunsAndThereIsNoKnee) {
    RunConfig base = sweep_config("1,2,4", false);
    base.sweep.plateau = 0.0;
    const auto result = run(base, {step(100), step(100), step(90)});
    EXPECT_EQ(result.basis, KneeBasis::None);
    EXPECT_EQ(result.stop, SweepStop::Completed);
    EXPECT_FALSE(result.knee.has_value());
    EXPECT_FALSE(result.all_passed);
    EXPECT_EQ(result.peak_throughput, 0U);  // the first of equal peaks
    EXPECT_FALSE(result.failed());
    // An abort still stops it, with no knee to report.
    const auto stopped = run(base, {step(100), aborted()});
    EXPECT_EQ(stopped.stop, SweepStop::Aborted);
    EXPECT_FALSE(stopped.knee.has_value());
}

TEST(SweepRunner, OnStepSeesEveryStepAndTheStopWithTheLast) {
    std::vector<std::pair<std::size_t, SweepStop>> calls;
    engine::SweepRunner runner(
        sweep_config("1,2,4"),
        [](const RunConfig& /*cfg*/, const engine::StepInfo& info) {
            return step(10, info.index == 0 ? 1.0 : 0.1);
        },
        [&](const SweepResult& so_far, const engine::StepInfo& info) {
            EXPECT_EQ(so_far.steps.size(), info.index + 1);
            EXPECT_EQ(info.count, 3U);
            calls.emplace_back(info.index, so_far.stop);
        });
    (void)runner.run();
    ASSERT_EQ(calls.size(), 2U);
    EXPECT_EQ(calls[0].second, SweepStop::Completed);  // not stopping yet
    EXPECT_EQ(calls[1].second, SweepStop::BelowGoodput);
}

TEST(SweepRunner, RejectsAConfigurationWithoutValidLevels) {
    const auto noop = [](const RunConfig&, const engine::StepInfo&) { return step(0); };
    EXPECT_THROW(engine::SweepRunner(sweep_config(""), noop), std::invalid_argument);
    EXPECT_THROW(engine::SweepRunner(sweep_config("4,2"), noop), std::invalid_argument);
}

TEST(SweepStopNames, AreTheSweepJsonValues) {
    EXPECT_EQ(engine::to_string(SweepStop::Completed), "completed");
    EXPECT_EQ(engine::to_string(SweepStop::BelowGoodput), "below_goodput");
    EXPECT_EQ(engine::to_string(SweepStop::Plateau), "plateau");
    EXPECT_EQ(engine::to_string(SweepStop::ClientSaturated), "client_saturated");
    EXPECT_EQ(engine::to_string(SweepStop::AllFailed), "all_failed");
    EXPECT_EQ(engine::to_string(SweepStop::Aborted), "aborted");
    EXPECT_EQ(engine::to_string(SweepStop::StartupFailed), "startup_failed");
    EXPECT_EQ(engine::to_string(KneeBasis::Slo), "slo");
    EXPECT_EQ(engine::to_string(KneeBasis::Throughput), "throughput");
    EXPECT_EQ(engine::to_string(KneeBasis::None), "none");
}

// ------------------------------------------------------------------ open files

TEST(OpenFileWarning, ClosedLoopNeedsAConnectionPerStreamPlusHeadroom) {
    const RunConfig base = sweep_config("1:1024:x2");
    const auto warning = engine::open_file_warning(base, 1024, 256);
    ASSERT_TRUE(warning.has_value());
    EXPECT_NE(warning->find("concurrency 1024"), std::string::npos) << *warning;
    EXPECT_NE(warning->find("about 1088 open files"), std::string::npos) << *warning;
    EXPECT_NE(warning->find("the limit is 256"), std::string::npos) << *warning;
    EXPECT_NE(warning->find("`ulimit -n 2048`"), std::string::npos) << *warning;
    EXPECT_FALSE(engine::open_file_warning(base, 1024, 1088).has_value());
    EXPECT_TRUE(engine::open_file_warning(base, 1024, 1087).has_value());
}

TEST(OpenFileWarning, MaxConnectionsCapsTheNeedAndIsTheOnlyEstimateInOpenLoop) {
    RunConfig base = sweep_config("1:1024:x2");
    base.max_connections = 100;
    EXPECT_FALSE(engine::open_file_warning(base, 1024, 256).has_value());
    base.mode = LoadMode::Poisson;
    base.max_connections = 0;
    EXPECT_FALSE(engine::open_file_warning(base, 5000, 256).has_value());  // unknown
    base.max_connections = 500;
    const auto warning = engine::open_file_warning(base, 5000, 256);
    ASSERT_TRUE(warning.has_value());
    EXPECT_NE(warning->find("rate 5000"), std::string::npos) << *warning;
    EXPECT_NE(warning->find("500 connections"), std::string::npos) << *warning;
}

TEST(OpenFileLimit, IsPositiveWhenKnown) {
    if (const auto limit = engine::open_file_limit()) {
        EXPECT_GT(*limit, 0U);
    }
}
