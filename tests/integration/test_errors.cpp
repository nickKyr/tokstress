#include <gtest/gtest.h>

#include "test_helpers.hpp"
#include "tokstress/engine/engine.hpp"
#include "tokstress/report/reporter.hpp"

using namespace tokstress;

// Acceptance criterion: "errors are classified and counted, not crashes: connection refused,
// HTTP 4xx/5xx, mid-stream disconnect, timeout." Each case below is its own test so a failure
// points at exactly which failure mode broke, rather than one combined pass/fail.

#ifdef __APPLE__
TEST(ErrorsIntegration, FullAcceptQueueIsConnectReset) {
    asio::io_context io;
    asio::ip::tcp::acceptor acceptor(io, asio::ip::tcp::v4());
    acceptor.bind(asio::ip::tcp::endpoint(asio::ip::address_v4::loopback(), 0));
    acceptor.listen(4);  // and never accept
    RunConfig cfg;
    cfg.url = "http://127.0.0.1:" + std::to_string(acceptor.local_endpoint().port()) + "/v1";
    cfg.model = "m";
    cfg.concurrency = 100;
    cfg.duration = std::chrono::milliseconds(500);
    cfg.drain_timeout = std::chrono::milliseconds(1);
    cfg.prewarm_connections = false;
    cfg.abort_after = std::chrono::seconds(0);
    cfg.progress = false;
    report::Reporter reporter;
    const auto summary = engine::Engine(cfg).run(reporter);
    EXPECT_GT(summary.errors_of(ErrorKind::ConnectReset), 0U);
    EXPECT_EQ(summary.errors_of(ErrorKind::ConnectRefused), 0U);
}
#endif

TEST(ErrorsIntegration, ConnectionRefusedIsClassifiedConnectRefused) {
    RunConfig cfg;
    cfg.url = "http://127.0.0.1:1";  // nothing listens on port 1
    cfg.model = "m";
    cfg.concurrency = 4;
    cfg.duration = std::chrono::milliseconds(500);
    cfg.connect_timeout = std::chrono::seconds(2);
    cfg.workers = 1;
    cfg.prewarm_connections = false;  // with pre-warm the run would refuse to start
    cfg.progress = false;

    engine::Engine engine(cfg);
    report::Reporter null_reporter;
    const auto summary = engine.run(null_reporter);

    EXPECT_GT(summary.total_requests, 0U);
    EXPECT_EQ(summary.succeeded, 0U);
    EXPECT_GT(summary.errors_of(ErrorKind::ConnectRefused), 0U);
}

TEST(ErrorsIntegration, HttpErrorStatusIsClassifiedAndCounted) {
    mock::MockConfig mock_cfg;
    mock_cfg.error_status = 500;
    mock_cfg.error_probability = 1.0;
    mock::MockServer server(mock_cfg);
    server.start();

    RunConfig cfg = test::config_for(server);
    cfg.duration = std::chrono::milliseconds(500);

    engine::Engine engine(cfg);
    report::Reporter null_reporter;
    const auto summary = engine.run(null_reporter);

    EXPECT_GT(summary.total_requests, 0U);
    EXPECT_EQ(summary.succeeded, 0U);
    EXPECT_GT(summary.errors_of(ErrorKind::HttpError), 0U);
}

TEST(ErrorsIntegration, HttpClientErrorStatusAlsoClassified) {
    mock::MockConfig mock_cfg;
    mock_cfg.error_status = 429;
    mock_cfg.error_probability = 1.0;
    mock::MockServer server(mock_cfg);
    server.start();

    RunConfig cfg = test::config_for(server);
    cfg.duration = std::chrono::milliseconds(500);

    engine::Engine engine(cfg);
    report::Reporter null_reporter;
    const auto summary = engine.run(null_reporter);
    EXPECT_GT(summary.errors_of(ErrorKind::HttpError), 0U);
}

TEST(ErrorsIntegration, MidStreamDisconnectIsClassified) {
    mock::MockConfig mock_cfg;
    mock_cfg.ttft = std::chrono::milliseconds(5);
    mock_cfg.itl = std::chrono::milliseconds(5);
    mock_cfg.output_tokens = 20;
    mock_cfg.disconnect_after_tokens = 3;  // closes the socket well before [DONE]
    mock::MockServer server(mock_cfg);
    server.start();

    RunConfig cfg = test::config_for(server);
    cfg.duration = std::chrono::milliseconds(500);

    engine::Engine engine(cfg);
    report::Reporter null_reporter;
    const auto summary = engine.run(null_reporter);

    EXPECT_GT(summary.total_requests, 0U);
    EXPECT_EQ(summary.succeeded, 0U);
    EXPECT_GT(summary.errors_of(ErrorKind::MidStreamDisconnect), 0U);
}

TEST(ErrorsIntegration, TtftTimeoutIsClassified) {
    mock::MockConfig mock_cfg;
    mock_cfg.stall = true;  // never responds
    mock::MockServer server(mock_cfg);
    server.start();

    RunConfig cfg = test::config_for(server);
    cfg.concurrency = 2;
    cfg.duration = std::chrono::milliseconds(500);
    cfg.ttft_timeout = std::chrono::milliseconds(100);
    cfg.drain_timeout = std::chrono::milliseconds(500);

    engine::Engine engine(cfg);
    report::Reporter null_reporter;
    const auto summary = engine.run(null_reporter);

    EXPECT_GT(summary.total_requests, 0U);
    EXPECT_GT(summary.errors_of(ErrorKind::TtftTimeout), 0U);
}

TEST(ErrorsIntegration, RunCompletesWithNonZeroErrorRateInsteadOfCrashing) {
    // The overarching promise behind every case above: a run full of nothing but errors still
    // returns a well-formed summary rather than throwing or aborting.
    mock::MockConfig mock_cfg;
    mock_cfg.error_status = 500;
    mock_cfg.error_probability = 1.0;
    mock::MockServer server(mock_cfg);
    server.start();
    RunConfig cfg = test::config_for(server);
    cfg.duration = std::chrono::milliseconds(500);

    engine::Engine engine(cfg);
    report::Reporter null_reporter;
    stats::RunSummary summary;
    EXPECT_NO_THROW({ summary = engine.run(null_reporter); });
    EXPECT_DOUBLE_EQ(summary.error_rate(), 1.0);
}
