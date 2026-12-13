#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <random>

#include "tokstress/stats/log_bins.hpp"

using namespace tokstress::stats;

TEST(LogBins, IndexIsFloorOfLog2TimesBinsPerOctave) {
    std::mt19937_64 rng(7);
    std::uniform_real_distribution<double> exponent(-9.0, 22.0);  // 2 us to 1 h
    for (const int per_octave : {1, 2, 4, 8, 16, 32}) {
        for (int i = 0; i < 20'000; ++i) {
            const double ms = std::exp2(exponent(rng));
            const double exact = std::log2(ms) * per_octave;
            if (std::abs(exact - std::round(exact)) < 1e-9) {
                continue;  // on an edge: the libm result is the uncertain one
            }
            EXPECT_EQ(log_bin_index(ms, per_octave), static_cast<std::int32_t>(std::floor(exact)))
                << ms << " ms, " << per_octave << " per octave";
        }
    }
}

TEST(LogBins, EdgesArePowersOfTwoAndValuesLieBetweenThem) {
    EXPECT_EQ(log_bin_edge(0, 8), 1.0);
    EXPECT_EQ(log_bin_edge(8, 8), 2.0);
    EXPECT_EQ(log_bin_edge(-8, 8), 0.5);
    EXPECT_EQ(log_bin_edge(-3, 1), 0.125);
    EXPECT_EQ(log_bin_edge(4, 8), std::sqrt(2.0));
    EXPECT_EQ(log_bin_index(2.0, 8), 8) << "an edge belongs to the bin above it";
    EXPECT_EQ(log_bin_index(std::nextafter(2.0, 0.0), 8), 7);
    for (const double ms : {0.0015, 0.73, 1.0, 12.5, 999.0, 3.6e6}) {
        const auto i = log_bin_index(ms, 32);
        EXPECT_LE(log_bin_edge(i, 32), ms);
        EXPECT_LT(ms, log_bin_edge(i + 1, 32));
    }
}

TEST(LogBins, TimesBelowOneMicrosecondCountAsOne) {
    EXPECT_EQ(log_bin_index(0.0, 8), log_bin_index(kMinBinnedMs, 8));
    EXPECT_EQ(log_bin_index(-5.0, 8), log_bin_index(kMinBinnedMs, 8));
    EXPECT_EQ(log_bin_index(std::nan(""), 8), log_bin_index(kMinBinnedMs, 8));
}

TEST(LogBinner, KeepsEightBinsPerOctaveWhenTheyFit) {
    LogBinner binner;
    binner.add(10.0, 3);
    binner.add(10.1);
    binner.add(40.0, 2);
    const auto bins = binner.bins();
    ASSERT_EQ(bins.size(), 17U) << "two octaves at 8 per octave, empty ones between kept";
    EXPECT_EQ(bins.front().count, 4U);
    EXPECT_EQ(bins.back().count, 2U);
    EXPECT_LE(bins.front().lo_ms, 10.0);
    EXPECT_GT(bins.back().hi_ms, 40.0);
    for (std::size_t i = 1; i < bins.size(); ++i) {
        EXPECT_EQ(bins[i].lo_ms, bins[i - 1].hi_ms) << "contiguous";
    }
}

TEST(LogBinner, NeverMoreThan200BinsHoweverWideTheRange) {
    LogBinner binner;
    std::uint64_t total = 0;
    for (double ms = 0.001; ms < 3.6e6; ms *= 1.01) {  // 1 us to 1 h: 32 octaves
        binner.add(ms);
        ++total;
    }
    const auto bins = binner.bins();
    EXPECT_LE(bins.size(), kMaxBins);
    EXPECT_GT(bins.size(), kMaxBins / 2) << "as fine as fits: 4 per octave here";
    std::uint64_t counted = 0;
    for (const auto& bin : bins) {
        counted += bin.count;
    }
    EXPECT_EQ(counted, total) << "coarsening keeps every value";
    EXPECT_LE(bins.front().lo_ms, 0.001);
    EXPECT_GT(bins.back().hi_ms, 3.5e6);
    EXPECT_LE(binner.bins(10).size(), 10U);
}

TEST(LogBinner, EmptyGivesNoBins) {
    EXPECT_TRUE(LogBinner{}.bins().empty());
    EXPECT_TRUE(LogBinner{}.empty());
}
