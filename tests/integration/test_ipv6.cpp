#include <gtest/gtest.h>

#include <asio.hpp>
#include <chrono>
#include <string>
#include <system_error>

#include "test_helpers.hpp"
#include "tokstress/engine/engine.hpp"
#include "tokstress/report/reporter.hpp"

using namespace tokstress;
using namespace std::chrono_literals;

// A run against http://[::1]:<port>/v1: the brackets come off for connecting, and go back on in
// the Host header (RFC 7230 5.4).

namespace {

/// Whether this machine can listen on ::1 (some containers have no IPv6 at all).
bool has_ipv6_loopback() {
    try {
        asio::io_context io;
        asio::ip::tcp::acceptor acceptor(
            io, asio::ip::tcp::endpoint(asio::ip::address_v6::loopback(), 0));
        return true;
    } catch (const std::system_error&) {
        return false;
    }
}

}  // namespace

TEST(Ipv6, ARunAgainstTheIpv6LoopbackSendsTheHostInBrackets) {
    if (!has_ipv6_loopback()) {
        GTEST_SKIP() << "no IPv6 loopback";
    }
    mock::MockConfig mock_cfg;
    mock_cfg.ttft = 2ms;
    mock_cfg.itl = 1ms;
    mock_cfg.output_tokens = 2;
    mock_cfg.ipv6 = true;
    mock_cfg.record_prompts = true;
    mock::MockServer server(mock_cfg);
    server.start();
    const std::string authority = "[::1]:" + std::to_string(server.port());
    RunConfig cfg = test::config_for(server);
    ASSERT_EQ(cfg.url, "http://" + authority + "/v1");

    report::Reporter reporter;
    const auto summary = engine::Engine(cfg).run(reporter);
    server.stop();

    EXPECT_GT(summary.succeeded, 0U);
    EXPECT_EQ(summary.error_count(), 0U);
    const auto received = server.received_requests();
    ASSERT_FALSE(received.empty());
    EXPECT_NE(received.front().head.find("\r\nHost: " + authority + "\r\n"), std::string::npos)
        << received.front().head;
}
