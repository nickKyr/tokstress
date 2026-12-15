#include <gtest/gtest.h>

#include "tokstress/net/http1_client.hpp"
#include "tokstress/net/http_request.hpp"
#include "tokstress/net/stream.hpp"

using namespace tokstress::net;

TEST(ParseEndpoint, PlainHttpWithDefaultPort) {
    const auto ep = parse_endpoint("http://localhost:8000/v1");
    EXPECT_FALSE(ep.use_tls);
    EXPECT_EQ(ep.host, "localhost");
    EXPECT_EQ(ep.port, "8000");
    EXPECT_EQ(ep.base_path, "/v1");
}

TEST(ParseEndpoint, HttpsDefaultsPort443) {
    const auto ep = parse_endpoint("https://api.example.com/v1");
    EXPECT_TRUE(ep.use_tls);
    EXPECT_EQ(ep.host, "api.example.com");
    EXPECT_EQ(ep.port, "443");
}

TEST(ParseEndpoint, HttpDefaultsPort80WhenNoneGiven) {
    const auto ep = parse_endpoint("http://localhost/v1");
    EXPECT_EQ(ep.port, "80");
}

TEST(ParseEndpoint, NoPathMeansEmptyBasePath) {
    const auto ep = parse_endpoint("http://localhost:8000");
    EXPECT_EQ(ep.base_path, "");
}

TEST(ParseEndpoint, TrailingSlashStripped) {
    const auto ep = parse_endpoint("http://localhost:8000/v1/");
    EXPECT_EQ(ep.base_path, "/v1");
}

TEST(ParseEndpoint, RejectsMissingScheme) {
    EXPECT_THROW((void)parse_endpoint("localhost:8000/v1"), std::invalid_argument);
}

TEST(ParseEndpoint, RejectsEmptyHost) {
    EXPECT_THROW((void)parse_endpoint("http:///v1"), std::invalid_argument);
}

TEST(HttpRequest, ClearResetsTargetHeadersAndBody) {
    HttpRequest req;
    req.target = "/x";
    req.headers.emplace_back("A", "B");
    req.body = "payload";
    req.clear();
    EXPECT_TRUE(req.target.empty());
    EXPECT_TRUE(req.headers.empty());
    EXPECT_TRUE(req.body.empty());
}

TEST(ClassifyConnectError, SeparatesRefusedAndReset) {
    using tokstress::ErrorKind;
    using tokstress::net::classify_connect_error;
    EXPECT_EQ(classify_connect_error(asio::error::connection_refused), ErrorKind::ConnectRefused);
    EXPECT_EQ(classify_connect_error(asio::error::connection_reset), ErrorKind::ConnectReset);
    EXPECT_EQ(classify_connect_error(asio::error::host_unreachable), ErrorKind::ConnectFailed);
    EXPECT_EQ(classify_connect_error(asio::error::no_descriptors), ErrorKind::ConnectFailed);
    EXPECT_EQ(to_string(ErrorKind::ConnectRefused), "connect_refused");
    EXPECT_EQ(to_string(ErrorKind::ConnectReset), "connect_reset");
}

TEST(ClassifyConnectError, IsConnectError) {
    using tokstress::ErrorKind;
    for (const auto kind : {ErrorKind::ConnectRefused, ErrorKind::ConnectReset,
                            ErrorKind::ConnectFailed, ErrorKind::ConnectTimeout}) {
        EXPECT_TRUE(is_connect_error(kind));
    }
    EXPECT_FALSE(is_connect_error(ErrorKind::None));
    EXPECT_FALSE(is_connect_error(ErrorKind::NoResponse));
    EXPECT_FALSE(is_connect_error(ErrorKind::ConnectionWaitTimeout));
}

TEST(SendsSni, ForDnsNamesOnly) {
    EXPECT_TRUE(sends_sni("localhost"));
    EXPECT_TRUE(sends_sni("api.example.com"));
    EXPECT_TRUE(sends_sni("10.0.0.5.nip.io")) << "a DNS name that contains an address";
    EXPECT_FALSE(sends_sni("10.0.0.5"));
    EXPECT_FALSE(sends_sni("127.0.0.1"));
    EXPECT_FALSE(sends_sni("::1"));
    EXPECT_FALSE(sends_sni("[::1]")) << "as an IPv6 host is written in a URL";
    EXPECT_FALSE(sends_sni("[2001:db8::1]"));
}
