#include <gtest/gtest.h>

#include <stdexcept>
#include <string>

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

namespace {

/// The message `parse_endpoint(url)` throws; empty if it does not throw.
std::string error_of(const std::string& url) {
    try {
        (void)parse_endpoint(url);
    } catch (const std::invalid_argument& e) {
        return e.what();
    }
    return "";
}

}  // namespace

TEST(ParseEndpoint, Ipv6InBrackets) {
    const auto ep = parse_endpoint("http://[::1]:8000/v1");
    EXPECT_EQ(ep.host, "::1") << "without brackets, as the resolver and TLS want it";
    EXPECT_EQ(ep.port, "8000");
    EXPECT_EQ(ep.base_path, "/v1");

    const auto tls = parse_endpoint("https://[2001:db8::1]/v1");
    EXPECT_EQ(tls.host, "2001:db8::1");
    EXPECT_EQ(tls.port, "443");
    EXPECT_EQ(parse_endpoint("http://[::1]").port, "80");
    EXPECT_EQ(parse_endpoint("http://[::ffff:127.0.0.1]:8000").host, "::ffff:127.0.0.1");
}

TEST(ParseEndpoint, MalformedIpv6IsAnInvalidUrl) {
    EXPECT_EQ(error_of("http://[::1:8000/v1"),
              "invalid URL http://[::1:8000/v1: an IPv6 address must end with ']'");
    EXPECT_EQ(
        error_of("http://[::1]8000/v1"),
        "invalid URL http://[::1]8000/v1: only ':port' may follow the ']' of an IPv6 address");
    EXPECT_EQ(error_of("http://[]:8000/v1"), "invalid URL http://[]:8000/v1: no host");
    EXPECT_EQ(error_of("http://::1:8000/v1"),
              "invalid URL http://::1:8000/v1: an IPv6 address must be in brackets, e.g. "
              "http://[::1]:8000/v1");
}

TEST(ParseEndpoint, ZoneIdsAreNotSupportedAndSaySo) {
    for (const char* url : {"http://[fe80::1%25eth0]:8000/v1", "http://[fe80::1%eth0]:8000/v1"}) {
        EXPECT_EQ(error_of(url), "invalid URL " + std::string(url) +
                                     ": IPv6 zone IDs (the '%' part) are not supported; use an "
                                     "address without one");
    }
}

TEST(ParseEndpoint, AnEmptyPortIsAnInvalidUrl) {
    EXPECT_EQ(error_of("http://localhost:/v1"),
              "invalid URL http://localhost:/v1: the port is empty");
    EXPECT_EQ(error_of("http://[::1]:/v1"), "invalid URL http://[::1]:/v1: the port is empty");
}

TEST(ParseEndpoint, APortMustBeANumberFrom1To65535) {
    for (const char* port :
         {"abc", "80a", "-1", "+80", " 80", "8.0", "0", "00", "65536", "99999", "4294967376"}) {
        const std::string url = "http://localhost:" + std::string(port) + "/v1";
        EXPECT_EQ(error_of(url), "invalid URL " + url +
                                     ": the port must be a number from 1 to 65535, not '" + port +
                                     "'")
            << port;
    }
    EXPECT_EQ(parse_endpoint("http://localhost:1/v1").port, "1");
    EXPECT_EQ(parse_endpoint("http://localhost:65535/v1").port, "65535");
    EXPECT_EQ(parse_endpoint("http://localhost:08000/v1").port, "8000") << "written in decimal";
    EXPECT_EQ(error_of("http://[::1]:0/v1"),
              "invalid URL http://[::1]:0/v1: the port must be a number from 1 to 65535, not '0'");
}

TEST(HostAndPort, BracketsAnIpv6Address) {
    EXPECT_EQ(host_and_port(parse_endpoint("http://localhost:8000/v1")), "localhost:8000");
    EXPECT_EQ(host_and_port(parse_endpoint("http://10.0.0.5/v1")), "10.0.0.5:80");
    EXPECT_EQ(host_and_port(parse_endpoint("http://[::1]:8000/v1")), "[::1]:8000");
    EXPECT_EQ(host_and_port(parse_endpoint("https://[2001:db8::1]/v1")), "[2001:db8::1]:443");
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
