#include <gtest/gtest.h>

#include <cmath>

#include "tokstress/stats/histogram.hpp"

using tokstress::stats::Histogram;

TEST(Histogram, EmptyHasZeroCount) {
    Histogram h;
    EXPECT_EQ(h.count(), 0);
}

TEST(Histogram, RecordsAndReportsPercentiles) {
    Histogram h;
    for (std::int64_t v = 1; v <= 1000; ++v) {
        h.record(v);
    }
    EXPECT_EQ(h.count(), 1000);
    EXPECT_EQ(h.min(), 1);
    // 3 significant figures bounds the relative error at 0.1% (docs/design.md 4) - allow a
    // correspondingly small tolerance rather than requiring bit-exact percentiles.
    EXPECT_NEAR(static_cast<double>(h.value_at_percentile(50.0)), 500.0, 500 * 0.001 + 1);
    EXPECT_NEAR(static_cast<double>(h.value_at_percentile(99.0)), 990.0, 990 * 0.001 + 1);
    EXPECT_EQ(h.max(), 1000);
}

TEST(Histogram, ClampsNonPositiveValuesInsteadOfDropping) {
    Histogram h;
    h.record(-5);
    h.record(0);
    EXPECT_EQ(h.count(), 2);
    EXPECT_EQ(h.min(), 1);
}

TEST(Histogram, MergeFromCombinesCounts) {
    Histogram a;
    Histogram b;
    for (int i = 0; i < 100; ++i) {
        a.record(10);
    }
    for (int i = 0; i < 50; ++i) {
        b.record(20);
    }
    a.merge_from(b);
    EXPECT_EQ(a.count(), 150);
    EXPECT_EQ(a.max(), 20);
}

TEST(Histogram, OutOfRangeValueIsClampedIntoTrackableRange) {
    Histogram h(1, 1000, 3);
    h.record(1'000'000);  // far beyond highest_trackable_value
    EXPECT_EQ(h.count(), 1);
    EXPECT_LE(h.max(), 1000);
}
