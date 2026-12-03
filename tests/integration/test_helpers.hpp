#pragma once

#include "tokstress/config.hpp"
#include "tokstress/mock/mock_server.hpp"

namespace tokstress::test {

/// A minimal closed-loop RunConfig pointed at `server`, for integration tests to customize.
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
    return cfg;
}

}  // namespace tokstress::test
