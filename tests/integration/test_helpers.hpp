#pragma once

#include <cstdint>

#include "tokstress/config.hpp"
#include "tokstress/mock/mock_server.hpp"

namespace tokstress::test {

/// The seed of every test run, so that results repeat: with a random seed per run (the CLI
/// default), Poisson arrival counts and prompt lengths differ from run to run, and assertions on
/// them fail by chance. A test of the random default resets `seed`.
inline constexpr std::uint64_t kTestSeed = 42;

/// A minimal closed-loop RunConfig pointed at `server`, seeded with `kTestSeed`, for integration
/// tests to customize.
inline RunConfig config_for(const mock::MockServer& server) {
    RunConfig cfg;
    cfg.url = server.base_url() + "/v1";
    cfg.model = "test-model";
    cfg.mode = LoadMode::ClosedLoop;
    cfg.concurrency = 8;
    cfg.duration = std::chrono::milliseconds(500);
    cfg.warmup = std::chrono::milliseconds(0);
    cfg.workers = 2;
    cfg.progress = false;
    cfg.seed = kTestSeed;
    return cfg;
}

}  // namespace tokstress::test
