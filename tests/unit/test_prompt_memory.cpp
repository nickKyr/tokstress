#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <limits>
#include <string>

#include "tokstress/config.hpp"
#include "tokstress/engine/prompt_memory.hpp"
#include "tokstress/engine/request_preparer.hpp"

using namespace tokstress;
using namespace std::chrono_literals;
using engine::MemoryVerdict;
using engine::PromptMemory;

namespace {

constexpr std::uint64_t kGiB = std::uint64_t{1} << 30U;
constexpr std::uint64_t kBufferCap = engine::RequestPreparer::kMaxBufferedBytes;

/// A closed-loop run of fixed 1,000-token prompts: each body is 4 x 1000 + 1024 bytes.
RunConfig closed_loop(unsigned concurrency, double input_mean = 1000) {
    RunConfig cfg;
    cfg.mode = LoadMode::ClosedLoop;
    cfg.concurrency = concurrency;
    cfg.input_len.mean = input_mean;
    cfg.input_len.max_tokens = kMaxTokens;
    return cfg;
}

RunConfig open_loop(double rate, Duration request_timeout = 600s) {
    RunConfig cfg = closed_loop(1);
    cfg.mode = LoadMode::ConstantRate;
    cfg.rate_per_s = rate;
    cfg.request_timeout = request_timeout;
    return cfg;
}

}  // namespace

TEST(PromptMemory, TheLongestBodyIsTheInputsUpperEndWithinItsBoundsPlusThePrefix) {
    EXPECT_EQ(engine::longest_body_bytes(closed_loop(1)), 4U * 1000 + 1024);
    RunConfig cfg = closed_loop(1);
    cfg.input_len = {LengthDistKind::Uniform, 1000, 500, 1, 1200};  // a given max cuts the tail
    EXPECT_EQ(engine::longest_body_bytes(cfg), 4U * 1200 + 1024);
    cfg.prefix_groups = 3;
    cfg.prefix_tokens = 100;
    EXPECT_EQ(engine::longest_body_bytes(cfg), 4U * (1200 + 100) + 1024);
}

TEST(PromptMemory, ClosedLoopCountsQueuesThePreparingCopyAndEveryRequestInFlight) {
    // 4 workers share concurrency 16: each keeps 4 ready, prepares one (text and body), and the
    // 16 in flight are held twice (body and the bytes sent).
    const std::uint64_t body = 4U * 1000 + 1024;
    const PromptMemory memory = engine::estimate_prompt_memory(closed_loop(16), 4);
    EXPECT_EQ(memory.certain, 4 * (4 * body + 2 * body) + 16 * 2 * body);
    EXPECT_EQ(memory.estimated, 0U) << "nothing in closed loop is an estimate";
}

TEST(PromptMemory, AQueueStopsAtTheByteLimitButHoldsOne) {
    const std::uint64_t body = 4U * 1'000'000 + 1024;
    const PromptMemory memory = engine::estimate_prompt_memory(closed_loop(64, 1'000'000), 1);
    EXPECT_EQ(memory.certain, (kBufferCap + body) + 2 * body + 64 * 2 * body);
}

TEST(PromptMemory, EachWorkerKeepsItsOwnSharedPrefixes) {
    RunConfig cfg = closed_loop(2);
    cfg.prefix_groups = 3;
    cfg.prefix_tokens = 100;
    const std::uint64_t body = 4U * (1000 + 100) + 1024;
    const PromptMemory memory = engine::estimate_prompt_memory(cfg, 2);
    EXPECT_EQ(memory.certain, 2 * (2 * body + 2 * body + 3 * 400) + 2 * 2 * body);
}

TEST(PromptMemory, ASweepCountsItsHighestLevel) {
    RunConfig sweep = closed_loop(1);
    sweep.sweep.levels = "1:64:x2";
    EXPECT_EQ(engine::estimate_prompt_memory(sweep, 4).certain,
              engine::estimate_prompt_memory(closed_loop(64), 4).certain);
    RunConfig open = open_loop(1);
    open.sweep.levels = "2,4,8";
    EXPECT_EQ(engine::estimate_prompt_memory(open, 4).estimated,
              engine::estimate_prompt_memory(open_loop(8), 4).estimated);
}

TEST(PromptMemory, OpenLoopInFlightIsAnEstimateOfRateTimesTheTimeoutAtMost60Seconds) {
    const std::uint64_t body = 4U * 1000 + 1024;
    const std::uint64_t queue = 64 * body;  // the open-loop depth, far below the byte limit
    const PromptMemory capped = engine::estimate_prompt_memory(open_loop(10), 1);
    EXPECT_EQ(capped.certain, queue + 2 * body) << "only the preparer is certain";
    EXPECT_EQ(capped.estimated, 10 * 60 * 2 * body) << "600 s timeout, counted as 60 s";
    EXPECT_EQ(engine::estimate_prompt_memory(open_loop(10, 5s), 1).estimated, 10 * 5 * 2 * body)
        << "a timeout below the cap";
    EXPECT_EQ(engine::estimate_prompt_memory(open_loop(10, 0s), 1).estimated, 10 * 60 * 2 * body)
        << "no timeout: the cap";
}

TEST(PromptMemory, HugeSettingsSaturateInsteadOfWrapping) {
    constexpr auto kMax = std::numeric_limits<std::uint64_t>::max();
    RunConfig closed = closed_loop(std::numeric_limits<unsigned>::max(), kMaxTokens);
    closed.prefix_groups = std::numeric_limits<std::uint32_t>::max();
    closed.prefix_tokens = kMaxTokens;
    const PromptMemory big = engine::estimate_prompt_memory(closed, 1'000'000);
    EXPECT_GT(big.certain, std::uint64_t{1} << 50U);
    const PromptMemory huge = engine::estimate_prompt_memory(open_loop(1e300), 1);
    EXPECT_EQ(huge.estimated, kMax);
    EXPECT_EQ(huge.total(), kMax) << "saturates";
}

TEST(PromptMemoryCheck, AboveHalfOfMemoryFromCertainPartsIsAnErrorNamingTheFlags) {
    const RunConfig cfg = closed_loop(16);
    const auto check = engine::check_prompt_memory(cfg, {.certain = 4 * kGiB + kGiB / 2}, 8 * kGiB);
    EXPECT_EQ(check.verdict, MemoryVerdict::Error);
    EXPECT_EQ(check.message,
              "prompts would need at least about 4.5 GiB of memory, 56% of the 8.0 GiB available: "
              "lower --input-mean/--input-spread, --concurrency or --workers");
    EXPECT_EQ(engine::check_prompt_memory(cfg, {.certain = 4 * kGiB}, 8 * kGiB).verdict,
              MemoryVerdict::Warning)
        << "exactly half is not above it";
}

TEST(PromptMemoryCheck, TheErrorNamesThePrefixAndTheSweepWhenTheyApply) {
    RunConfig cfg = closed_loop(16);
    cfg.prefix_groups = 2;
    cfg.sweep.levels = "1:64:x2";
    EXPECT_EQ(engine::check_prompt_memory(cfg, {.certain = 6 * kGiB}, 8 * kGiB).message,
              "prompts would need at least about 6.0 GiB of memory, 75% of the 8.0 GiB available: "
              "lower --input-mean/--input-spread, --prefix-tokens, the highest --sweep level or "
              "--workers");
}

TEST(PromptMemoryCheck, AboveATenthIsAWarning) {
    const RunConfig cfg = closed_loop(16);
    const std::uint64_t memory = 10 * kGiB;
    const auto check = engine::check_prompt_memory(cfg, {.certain = 2 * kGiB}, memory);
    EXPECT_EQ(check.verdict, MemoryVerdict::Warning);
    EXPECT_EQ(check.message,
              "prompts will need about 2.0 GiB of memory, 20% of the 10.0 GiB available");
    EXPECT_EQ(engine::check_prompt_memory(cfg, {.certain = kGiB}, memory).verdict,
              MemoryVerdict::Fine)
        << "exactly a tenth is not above it";
}

TEST(PromptMemoryCheck, OpenLoopsEstimateOnlyWarnsAndSaysItIsAnEstimate) {
    const RunConfig cfg = open_loop(10);
    const auto check =
        engine::check_prompt_memory(cfg, {.certain = kGiB, .estimated = 6 * kGiB}, 8 * kGiB);
    EXPECT_EQ(check.verdict, MemoryVerdict::Warning) << "87% of memory, but most is the estimate";
    EXPECT_EQ(check.message,
              "prompts may need about 7.0 GiB of memory, 88% of the 8.0 GiB available (an "
              "estimate: it counts --rate x min(--request-timeout, 60 s) requests in flight); "
              "lower --input-mean/--input-spread, --rate, --request-timeout or --workers to reduce "
              "it");
    EXPECT_EQ(
        engine::check_prompt_memory(cfg, {.certain = 5 * kGiB, .estimated = kGiB}, 8 * kGiB)
            .message,
        "prompts would need at least about 5.0 GiB of memory, 63% of the 8.0 GiB available: lower "
        "--input-mean/--input-spread or --workers")
        << "the certain part alone can still be an error";
}

TEST(PromptMemoryCheck, UnknownMemoryIsANoteAndNoCheck) {
    const auto check =
        engine::check_prompt_memory(closed_loop(16), {.certain = 1000 * kGiB}, std::nullopt);
    EXPECT_EQ(check.verdict, MemoryVerdict::Note);
    EXPECT_EQ(check.message,
              "could not read the memory size of this machine; prompt memory is not checked");
}

TEST(PromptMemoryCheck, NormalRunsGetNothingEvenWithOneGiB) {
    RunConfig readme = closed_loop(8, 128);  // the README's Quick start
    readme.input_len.max_tokens = 4096;
    for (const RunConfig& cfg : {RunConfig{}, readme}) {
        const auto check =
            engine::check_prompt_memory(cfg, engine::estimate_prompt_memory(cfg, 8), kGiB);
        EXPECT_EQ(check.verdict, MemoryVerdict::Fine) << check.message;
        EXPECT_TRUE(check.message.empty());
    }
}

TEST(PromptMemory, CgroupLimitsAreParsedAndNoLimitIsNone) {
    EXPECT_EQ(engine::parse_cgroup_memory_limit("2147483648\n"), 2147483648U);
    EXPECT_EQ(engine::parse_cgroup_memory_limit("max\n"), std::nullopt) << "cgroup v2, no limit";
    EXPECT_EQ(engine::parse_cgroup_memory_limit("9223372036854771712\n"), std::nullopt)
        << "cgroup v1, no limit";
    for (const char* bad : {"", "\n", "abc", "12abc", "-1", "0"}) {
        EXPECT_EQ(engine::parse_cgroup_memory_limit(bad), std::nullopt) << bad;
    }
}

TEST(PromptMemory, PhysicalMemoryIsReadOnMacOsAndLinux) {
#if defined(__APPLE__) || defined(__linux__)
    const auto bytes = engine::physical_memory_bytes();
    ASSERT_TRUE(bytes.has_value());
    EXPECT_GE(*bytes, 256U * (1U << 20U)) << "at least 256 MiB";
    EXPECT_LE(*bytes, std::uint64_t{64} << 40U) << "at most 64 TiB";
#else
    GTEST_SKIP() << "no memory size on this platform";
#endif
}
