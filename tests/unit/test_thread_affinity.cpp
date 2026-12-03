#include <gtest/gtest.h>

#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "tokstress/engine/thread_affinity.hpp"

#ifdef __linux__
#include <sched.h>
#endif

using namespace tokstress::engine;

TEST(ThreadAffinity, SelectsAllowedCpusInOrderAndWraps) {
    const std::vector<std::size_t> allowed{2, 3, 7};
    EXPECT_EQ(select_cpu(allowed, 0), 2U);
    EXPECT_EQ(select_cpu(allowed, 2), 7U);
    EXPECT_EQ(select_cpu(allowed, 3), 2U);
    EXPECT_EQ(select_cpu(allowed, 100), 3U);
}

TEST(ThreadAffinity, PinsOnLinuxAndReportsAnErrorElsewhere) {
    std::optional<std::string> error;
    [[maybe_unused]] int cpus_after = 0;
    std::thread([&] {  // not the test's own thread, which must stay unpinned
        error = pin_current_thread(0);
#ifdef __linux__
        cpu_set_t set;
        CPU_ZERO(&set);
        sched_getaffinity(0, sizeof(set), &set);
        cpus_after = CPU_COUNT(&set);
#endif
    })
        .join();
#ifdef __linux__
    EXPECT_TRUE(thread_pinning_supported());
    EXPECT_FALSE(error.has_value()) << error.value_or("");
    EXPECT_EQ(cpus_after, 1);
#else
    EXPECT_FALSE(thread_pinning_supported());
    EXPECT_TRUE(error.has_value());
#endif
}
