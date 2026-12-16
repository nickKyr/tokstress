#include <gtest/gtest.h>
#include <unistd.h>

#include <fstream>
#include <limits>
#include <map>
#include <memory>
#include <random>
#include <set>

#include "tokstress/workload/jsonl_replay_workload.hpp"
#include "tokstress/workload/length_distribution.hpp"
#include "tokstress/workload/prompt_hash.hpp"
#include "tokstress/workload/random_text.hpp"
#include "tokstress/workload/shared_prefix_workload.hpp"
#include "tokstress/workload/synthetic_workload.hpp"

using namespace tokstress;
using namespace tokstress::workload;

TEST(LengthDistribution, ASpreadOfZeroOrBelowIsAFixedLength) {
    // Normal with a standard deviation of 0, uniform with a > b: no distribution is built.
    std::mt19937_64 rng(7);
    for (const auto kind : {LengthDistKind::Uniform, LengthDistKind::Normal}) {
        for (const double spread : {0.0, -5.0, -1e300}) {
            SCOPED_TRACE(spread);
            const LengthDistribution dist{kind, 200, spread, 1, 4096};
            for (int i = 0; i < 100; ++i) {
                ASSERT_EQ(sample_length(dist, rng), 200U);
            }
        }
    }
}

TEST(LengthDistribution, ANonFiniteMeanStillGivesALengthWithinTheBounds) {
    // Only without validate(); the cast to an integer must never see a NaN.
    std::mt19937_64 rng(7);
    for (const double mean :
         {std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity()}) {
        const LengthDistribution dist{LengthDistKind::Fixed, mean, 0, 10, 4096};
        const auto length = sample_length(dist, rng);
        EXPECT_GE(length, 10U);
        EXPECT_LE(length, 4096U);
    }
}

TEST(LengthDistribution, FixedReturnsExactValue) {
    LengthDistribution dist;
    dist.kind = LengthDistKind::Fixed;
    dist.mean = 64;
    dist.min_tokens = 1;
    dist.max_tokens = 1000;
    std::mt19937_64 rng(1);
    for (int i = 0; i < 20; ++i) {
        EXPECT_EQ(sample_length(dist, rng), 64U);
    }
}

TEST(LengthDistribution, UniformStaysWithinSpreadAndBounds) {
    LengthDistribution dist;
    dist.kind = LengthDistKind::Uniform;
    dist.mean = 100;
    dist.spread = 20;
    dist.min_tokens = 1;
    dist.max_tokens = 1000;
    std::mt19937_64 rng(2);
    for (int i = 0; i < 1000; ++i) {
        const auto v = sample_length(dist, rng);
        EXPECT_GE(v, 80U);
        EXPECT_LE(v, 120U);
    }
}

TEST(LengthDistribution, NormalClampedToConfiguredBounds) {
    LengthDistribution dist;
    dist.kind = LengthDistKind::Normal;
    dist.mean = 100;
    dist.spread = 1000;  // deliberately huge, to force clamping both ways
    dist.min_tokens = 10;
    dist.max_tokens = 200;
    std::mt19937_64 rng(3);
    for (int i = 0; i < 1000; ++i) {
        const auto v = sample_length(dist, rng);
        EXPECT_GE(v, 10U);
        EXPECT_LE(v, 200U);
    }
}

TEST(LengthDistribution, NeverReturnsZero) {
    LengthDistribution dist;
    dist.kind = LengthDistKind::Fixed;
    dist.mean = 0;
    dist.min_tokens = 0;
    dist.max_tokens = 0;
    std::mt19937_64 rng(4);
    EXPECT_GE(sample_length(dist, rng), 1U);
}

TEST(SyntheticWorkload, RespectsOutputLengthBoundsAndIsDeterministic) {
    LengthDistribution input;
    input.kind = LengthDistKind::Fixed;
    input.mean = 32;
    LengthDistribution output;
    output.kind = LengthDistKind::Fixed;
    output.mean = 16;

    SyntheticWorkload a(input, output, /*seed=*/123);
    SyntheticWorkload b(input, output, /*seed=*/123);
    EXPECT_TRUE(a.is_deterministic());

    for (std::uint64_t seq = 0; seq < 5; ++seq) {
        const auto req_a = a.next(seq);
        const auto req_b = b.next(seq);
        EXPECT_EQ(req_a.max_output_tokens, 16U);
        ASSERT_EQ(req_a.messages.size(), 1U);
        EXPECT_EQ(req_a.messages[0].role, "user");
        EXPECT_FALSE(req_a.messages[0].content.empty());
        // Two instances seeded identically must produce the identical sequence of requests.
        EXPECT_EQ(req_a.messages[0].content, req_b.messages[0].content);
        EXPECT_EQ(req_a.max_output_tokens, req_b.max_output_tokens);
    }
}

TEST(SharedPrefixWorkload, IdenticalPromptWithinGroupDifferentAcrossGroups) {
    LengthDistribution fixed16;
    fixed16.kind = LengthDistKind::Fixed;
    fixed16.mean = 16;
    auto inner = std::make_unique<SyntheticWorkload>(fixed16, fixed16, /*seed=*/1);
    SharedPrefixWorkload shared(std::move(inner), /*groups=*/3, /*prefix_tokens=*/32);

    std::map<std::uint32_t, std::string> prompt_by_group;
    for (std::uint64_t seq = 0; seq < 30; ++seq) {
        const auto req = shared.next(seq);
        ASSERT_GE(req.messages.size(), 2U) << "shared prefix must prepend a system message";
        EXPECT_EQ(req.messages[0].role, "system");
        ASSERT_NE(req.prefix_group, 0U) << "0 means 'no group', must not be used when enabled";

        const auto it = prompt_by_group.find(req.prefix_group);
        if (it == prompt_by_group.end()) {
            prompt_by_group[req.prefix_group] = req.messages[0].content;
        } else {
            EXPECT_EQ(it->second, req.messages[0].content)
                << "system prompt must be byte-identical within group " << req.prefix_group;
        }
    }

    std::set<std::uint32_t> groups_seen;
    std::set<std::string> distinct_prompts;
    for (const auto& [group, prompt] : prompt_by_group) {
        groups_seen.insert(group);
        distinct_prompts.insert(prompt);
    }
    EXPECT_EQ(groups_seen.size(), 3U);
    EXPECT_EQ(distinct_prompts.size(), 3U) << "prompts must differ across groups";
}

TEST(RandomText, ExactLengthAndDifferentEveryTime) {
    EXPECT_EQ(std::set<std::string_view>(kWords.begin(), kWords.end()).size(), kWords.size());
    std::mt19937_64 rng(1);
    for (const std::size_t chars : {0U, 1U, 4U, 5U, 4800U}) {
        EXPECT_EQ(make_random_text(chars, rng).size(), chars);
    }
    EXPECT_NE(make_random_text(100, rng).substr(0, 24), make_random_text(100, rng).substr(0, 24));
}

TEST(MixSeed, NeighbouringSeedsAndStreamsDoNotOverlap) {
    std::set<std::uint64_t> seen;
    for (std::uint64_t seed = 0; seed < 50; ++seed) {
        for (std::uint64_t stream = 0; stream < 50; ++stream) {
            seen.insert(mix_seed(seed, stream));
        }
    }
    EXPECT_EQ(seen.size(), 2500U);
}

TEST(SharedPrefixWorkload, RejectsZeroGroups) {
    LengthDistribution fixed16;
    fixed16.kind = LengthDistKind::Fixed;
    fixed16.mean = 16;
    auto inner = std::make_unique<SyntheticWorkload>(fixed16, fixed16, 1);
    EXPECT_THROW(SharedPrefixWorkload(std::move(inner), 0, 32), std::invalid_argument);
}

namespace {
std::string write_temp_file(const std::string& content) {
    const std::string path = std::string(std::getenv("TMPDIR") ? std::getenv("TMPDIR") : "/tmp") +
                             "/tokstress_workload_test_" + std::to_string(::getpid()) + ".jsonl";
    std::ofstream file(path);
    file << content;
    return path;
}
}  // namespace

TEST(JsonlReplayWorkload, LoadsMessagesFormat) {
    const std::string path = write_temp_file(R"({"messages":[{"role":"user","content":"hi"}]})"
                                             "\n"
                                             R"({"messages":[{"role":"user","content":"there"}]})"
                                             "\n");
    JsonlReplayWorkload workload(path);
    EXPECT_EQ(workload.loaded_rows(), 2U);
    const auto req0 = workload.next(0);
    ASSERT_EQ(req0.messages.size(), 1U);
    EXPECT_EQ(req0.messages[0].content, "hi");
    std::remove(path.c_str());
}

TEST(JsonlReplayWorkload, LoadsShareGptFormatAndMapsRoles) {
    const std::string path = write_temp_file(
        R"({"conversations":[{"from":"system","value":"sys"},{"from":"human","value":"hello"},{"from":"gpt","value":"hi"}]})"
        "\n");
    JsonlReplayWorkload workload(path);
    const auto req = workload.next(0);
    ASSERT_EQ(req.messages.size(), 3U);
    EXPECT_EQ(req.messages[0].role, "system");
    EXPECT_EQ(req.messages[1].role, "user");
    EXPECT_EQ(req.messages[2].role, "assistant");
    std::remove(path.c_str());
}

TEST(JsonlReplayWorkload, SkipsAndCountsMalformedRows) {
    const std::string path = write_temp_file(R"({"messages":[{"role":"user","content":"ok"}]})"
                                             "\n"
                                             "not json at all\n"
                                             R"({"no_messages_or_conversations": true})"
                                             "\n"
                                             "\n"  // blank line: not an error, just ignored
    );
    const auto loaded = JsonlReplayWorkload::load(path);
    EXPECT_EQ(loaded.rows->size(), 1U);
    EXPECT_EQ(loaded.skipped, 2U);
    std::remove(path.c_str());
}

TEST(JsonlReplayWorkload, ThrowsWhenNoUsableRows) {
    const std::string path = write_temp_file("garbage\nmore garbage\n");
    EXPECT_THROW(JsonlReplayWorkload{path}, std::runtime_error);
    std::remove(path.c_str());
}

TEST(JsonlReplayWorkload, ThrowsWhenFileMissing) {
    EXPECT_THROW(JsonlReplayWorkload{"/no/such/dataset.jsonl"}, std::runtime_error);
}

TEST(JsonlReplayWorkload, RoundRobinsOverRows) {
    const std::string path = write_temp_file(R"({"messages":[{"role":"user","content":"a"}]})"
                                             "\n"
                                             R"({"messages":[{"role":"user","content":"b"}]})"
                                             "\n");
    JsonlReplayWorkload workload(path);
    EXPECT_EQ(workload.next(0).messages[0].content, "a");
    EXPECT_EQ(workload.next(1).messages[0].content, "b");
    EXPECT_EQ(workload.next(2).messages[0].content, "a");
    std::remove(path.c_str());
}

TEST(PromptHash, StableKnownValuesAndEveryByteCounts) {
    // FNV-1a of nothing is its offset basis; pinned so that hashes stay comparable across versions.
    EXPECT_EQ(prompt_hash(GeneratedRequest{}), 0xCBF29CE484222325U);
    GeneratedRequest a;
    a.messages = {{"user", "a"}};
    // FNV-1a 64 of "user\0a\0".
    std::uint64_t expected = 0xCBF29CE484222325U;
    for (const char c : std::string("user\0a\0", 7)) {
        expected = (expected ^ static_cast<unsigned char>(c)) * 0x100000001B3U;
    }
    EXPECT_EQ(prompt_hash(a), expected);

    GeneratedRequest b = a;
    b.max_output_tokens = 7;
    b.prefix_group = 3;
    EXPECT_EQ(prompt_hash(a), prompt_hash(b)) << "only the messages count";
    b.messages[0].content = "b";
    EXPECT_NE(prompt_hash(a), prompt_hash(b));
    b.messages = {{"system", "a"}};
    EXPECT_NE(prompt_hash(a), prompt_hash(b)) << "the role counts";

    GeneratedRequest split;
    split.messages = {{"user", "ab"}, {"user", "c"}};
    GeneratedRequest moved;
    moved.messages = {{"user", "a"}, {"user", "bc"}};
    EXPECT_NE(prompt_hash(split), prompt_hash(moved)) << "message boundaries count";
}

TEST(PromptHash, HexIsSixteenLowerCaseDigits) {
    EXPECT_EQ(to_hex(0), "0000000000000000");
    EXPECT_EQ(to_hex(0xDEADBEEFU), "00000000deadbeef");
    EXPECT_EQ(to_hex(0xFFFF'FFFF'FFFF'FFFFU), "ffffffffffffffff");
}
