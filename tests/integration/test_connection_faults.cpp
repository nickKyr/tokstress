#include <gtest/gtest.h>

#include <asio.hpp>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include "test_helpers.hpp"
#include "tokstress/engine/engine.hpp"
#include "tokstress/net/connection_pool.hpp"
#include "tokstress/report/reporter.hpp"

using namespace tokstress;
using namespace std::chrono_literals;

// Regression tests for the faults found against a real llama.cpp server: idle keep-alive closes,
// streams that end without a terminator, and a server that is not (or no longer) there.

namespace {

/// Keeps the per-request records, which `RunSummary` does not expose.
class CapturingReporter final : public report::Reporter {
public:
    void on_run_start(const RunConfig& /*config*/) override { started = true; }
    void on_finish(const stats::RunSummary& /*summary*/,
                   std::span<const stats::RequestRecord> recs) override {
        records.assign(recs.begin(), recs.end());
    }
    bool started = false;
    std::vector<stats::RequestRecord> records;
};

/// A port that was free a moment ago: connecting to it is refused.
unsigned short refused_port() {
    asio::io_context io;
    asio::ip::tcp::acceptor acceptor(io,
                                     asio::ip::tcp::endpoint(asio::ip::address_v4::loopback(), 0));
    return acceptor.local_endpoint().port();
}

RunConfig config_for_refused_port() {
    RunConfig cfg;
    cfg.url = "http://127.0.0.1:" + std::to_string(refused_port()) + "/v1";
    cfg.model = "m";
    cfg.concurrency = 4;
    cfg.workers = 2;
    cfg.duration = 2s;
    cfg.progress = false;
    return cfg;
}

mock::MockConfig fast_mock() {
    mock::MockConfig cfg;
    cfg.ttft = 2ms;
    cfg.itl = 1ms;
    cfg.output_tokens = 6;
    return cfg;
}

stats::RunSummary run(const RunConfig& cfg) {
    report::Reporter reporter;
    return engine::Engine(cfg).run(reporter);
}

}  // namespace

// --- bug 1: idle keep-alive connections closed by the server ---------------------------------

TEST(StaleConnection, IdleCloseIsRetriedOnAFreshConnection) {
    auto mock_cfg = fast_mock();
    mock_cfg.idle_timeout = 50ms;
    mock::MockServer server(mock_cfg);
    server.start();

    RunConfig cfg = test::config_for(server);
    cfg.mode = LoadMode::ConstantRate;
    cfg.rate_per_s = 5.0;  // 200 ms gaps: every pooled connection is stale when reused
    cfg.concurrency = 1;
    cfg.workers = 1;
    cfg.duration = 2s;
    CapturingReporter reporter;
    const auto summary = engine::Engine(cfg).run(reporter);

    EXPECT_GT(summary.total_requests, 5U);
    EXPECT_EQ(summary.error_count(), 0U);
    EXPECT_EQ(summary.succeeded, summary.total_requests);
    EXPECT_GT(summary.retries, 0U);
    std::uint64_t record_retries = 0;
    for (const auto& rec : reporter.records) {
        EXPECT_LE(rec.retries, 1U);
        record_retries += rec.retries;
    }
    EXPECT_EQ(record_retries, summary.retries);
    EXPECT_EQ(server.request_count(), summary.total_requests) << "no request was served twice";
}

TEST(StaleConnection, HealthyKeepAliveIsNeverRetried) {
    mock::MockServer server(fast_mock());
    server.start();
    const auto summary = run(test::config_for(server));
    EXPECT_GT(summary.succeeded, 0U);
    EXPECT_EQ(summary.error_count(), 0U);
    EXPECT_EQ(summary.retries, 0U);
}

TEST(StaleConnection, RetriedOnlyOnceThenNoResponse) {
    auto mock_cfg = fast_mock();
    mock_cfg.close_before_response = true;
    mock::MockServer server(mock_cfg);
    server.start();

    RunConfig cfg = test::config_for(server);
    cfg.mode = LoadMode::ConstantRate;
    cfg.rate_per_s = 10.0;
    cfg.concurrency =
        1;  // exactly one pre-warmed connection, so one request starts on a reused one
    cfg.workers = 1;
    const auto summary = run(cfg);

    EXPECT_GT(summary.total_requests, 1U);
    EXPECT_EQ(summary.errors_of(ErrorKind::NoResponse), summary.total_requests);
    EXPECT_EQ(summary.errors_of(ErrorKind::MidStreamDisconnect), 0U);
    EXPECT_EQ(summary.retries, 1U);
    EXPECT_EQ(server.request_count(), summary.total_requests + 1);
}

TEST(StaleConnection, FreshConnectionIsNotRetried) {
    auto mock_cfg = fast_mock();
    mock_cfg.close_before_response = true;
    mock::MockServer server(mock_cfg);
    server.start();

    RunConfig cfg = test::config_for(server);
    cfg.prewarm_connections = false;
    cfg.max_consecutive_errors = 10;
    const auto summary = run(cfg);
    EXPECT_GT(summary.errors_of(ErrorKind::NoResponse), 0U);
    EXPECT_EQ(summary.retries, 0U);
}

TEST(StaleConnection, DisconnectAfterFirstByteIsNotRetried) {
    auto mock_cfg = fast_mock();
    mock_cfg.disconnect_after_tokens = 3;
    mock::MockServer server(mock_cfg);
    server.start();

    RunConfig cfg = test::config_for(server);
    cfg.max_consecutive_errors = 10;
    const auto summary = run(cfg);
    EXPECT_GT(summary.errors_of(ErrorKind::MidStreamDisconnect), 0U);
    EXPECT_EQ(summary.errors_of(ErrorKind::NoResponse), 0U);
    EXPECT_EQ(summary.retries, 0U);
}

// --- bug 2: streams that end without [DONE] or finish_reason ---------------------------------

namespace {

void expect_incomplete_and_unmeasured(const mock::MockConfig& mock_cfg, ErrorKind expected) {
    mock::MockServer server(mock_cfg);
    server.start();
    RunConfig cfg = test::config_for(server);
    cfg.max_consecutive_errors = 20;
    const auto summary = run(cfg);

    EXPECT_GT(summary.errors_of(expected), 0U);
    EXPECT_EQ(summary.errors_of(expected), summary.error_count());
    EXPECT_EQ(summary.succeeded, 0U);
    EXPECT_FALSE(summary.tokens_estimated);
    EXPECT_EQ(summary.finished_unknown, 0U);
    EXPECT_EQ(summary.ttft.count, 0U);
    EXPECT_EQ(summary.tpot.count, 0U);
    EXPECT_EQ(summary.itl.count, 0U) << "gaps of a failed stream must not be recorded";
    EXPECT_EQ(summary.e2e.count, 0U);
}

}  // namespace

TEST(IncompleteStream, CleanEndWithoutTerminator) {
    auto mock_cfg = fast_mock();
    mock_cfg.end_stream_after_tokens = 3;
    expect_incomplete_and_unmeasured(mock_cfg, ErrorKind::IncompleteStream);
}

TEST(IncompleteStream, AbruptCloseOfACloseDelimitedBody) {
    auto mock_cfg = fast_mock();
    mock_cfg.close_delimited = true;
    mock_cfg.disconnect_after_tokens = 3;
    expect_incomplete_and_unmeasured(mock_cfg, ErrorKind::IncompleteStream);
}

TEST(IncompleteStream, AbruptCloseOfAChunkedBodyIsMidStreamDisconnect) {
    auto mock_cfg = fast_mock();
    mock_cfg.disconnect_after_tokens = 3;
    expect_incomplete_and_unmeasured(mock_cfg, ErrorKind::MidStreamDisconnect);
}

TEST(IncompleteStream, CompleteCloseDelimitedBodySucceeds) {
    auto mock_cfg = fast_mock();
    mock_cfg.close_delimited = true;
    mock::MockServer server(mock_cfg);
    server.start();
    const auto summary = run(test::config_for(server));
    EXPECT_GT(summary.succeeded, 0U);
    EXPECT_EQ(summary.error_count(), 0U);
    EXPECT_GT(summary.itl.count, 0U);
}

// --- bug 3: dead servers ---------------------------------------------------------------------

TEST(DeadServer, PrewarmFailureAbortsBeforeTheRunStarts) {
    const RunConfig cfg = config_for_refused_port();
    CapturingReporter reporter;
    const auto started = tokstress::now();
    try {
        (void)engine::Engine(cfg).run(reporter);
        FAIL() << "expected StartupError";
    } catch (const engine::StartupError& e) {
        const std::string what = e.what();
        EXPECT_NE(what.find(cfg.url), std::string::npos) << what;
        EXPECT_NE(what.find("connect_failed"), std::string::npos) << what;
    }
    EXPECT_LT(tokstress::now() - started, 1s) << "must not wait out the duration";
    EXPECT_FALSE(reporter.started);
}

TEST(DeadServer, PoolPrewarmReportsTheFailure) {
    asio::io_context io;
    net::Endpoint endpoint;
    endpoint.host = "127.0.0.1";
    endpoint.port = std::to_string(refused_port());
    net::ConnectionPool pool(io.get_executor(), endpoint, nullptr, 0);
    std::optional<ErrorKind> error;
    asio::co_spawn(
        io, [&]() -> asio::awaitable<void> { error = co_await pool.prewarm(3, 1s); },
        asio::detached);
    io.run();
    EXPECT_EQ(error, ErrorKind::ConnectFailed);
    EXPECT_EQ(pool.open_connections(), 0U);
}

TEST(DeadServer, ClosedLoopSlotsBackOffAfterConnectFailures) {
    RunConfig cfg = config_for_refused_port();
    cfg.prewarm_connections = false;
    cfg.max_consecutive_errors = 0;
    const auto summary = run(cfg);

    EXPECT_GT(summary.errors_of(ErrorKind::ConnectFailed), 0U);
    EXPECT_FALSE(summary.abort_reason.has_value());
    // 50+100+200+400+500+500 ms: 7 attempts per slot in 2 s. (It was ~90 per slot per second.)
    EXPECT_LE(summary.total_requests, 4U * 7U);
    EXPECT_DOUBLE_EQ(summary.requests_per_s, 0.0) << "failures are not throughput";
    EXPECT_GT(summary.attempted_per_s, 0.0);
}

TEST(DeadServer, MaxConsecutiveErrorsAbortsTheRun) {
    RunConfig cfg = config_for_refused_port();
    cfg.prewarm_connections = false;
    cfg.max_consecutive_errors = 8;
    cfg.duration = 30s;
    CapturingReporter reporter;
    const auto started = tokstress::now();
    const auto summary = engine::Engine(cfg).run(reporter);

    EXPECT_LT(tokstress::now() - started, 5s);
    ASSERT_TRUE(summary.abort_reason.has_value());
    EXPECT_NE(summary.abort_reason->find("8 consecutive errors"), std::string::npos);
    EXPECT_GE(summary.error_count(), 8U);
    EXPECT_LE(summary.error_count(), 8U + cfg.concurrency);
    EXPECT_EQ(reporter.records.size(), summary.total_requests) << "partial results are reported";
    EXPECT_GT(summary.attempted_per_s, 1.0) << "rates use the time measured, not all 30 s";
}

TEST(DeadServer, AbortAlsoStopsASlowOpenLoopSchedule) {
    RunConfig cfg = config_for_refused_port();
    cfg.prewarm_connections = false;
    cfg.max_consecutive_errors = 1;
    cfg.mode = LoadMode::ConstantRate;
    cfg.rate_per_s = 1.0;  // one arrival per second per pair of workers: long timer waits
    cfg.duration = 60s;
    const auto started = tokstress::now();
    const auto summary = run(cfg);
    EXPECT_TRUE(summary.abort_reason.has_value());
    EXPECT_LT(tokstress::now() - started, 10s);
}

TEST(DeadServer, ServerDyingMidRunAborts) {
    auto server = std::make_unique<mock::MockServer>(fast_mock());
    server->start();
    RunConfig cfg = test::config_for(*server);
    cfg.max_consecutive_errors = 20;
    cfg.duration = 30s;
    std::thread killer([&server] {
        std::this_thread::sleep_for(300ms);
        server.reset();
    });
    const auto summary = run(cfg);
    killer.join();
    EXPECT_GT(summary.succeeded, 0U);
    EXPECT_TRUE(summary.abort_reason.has_value());
    EXPECT_GT(summary.attempted_per_s, summary.requests_per_s);
}
