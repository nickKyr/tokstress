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

TEST(ParseEndpoint, CredentialsAreRejectedWithTheApiKeyHintAndMasked) {
    const std::string why =
        ": credentials in the URL (user@ or user:password@) are not supported; pass the API key "
        "in TOKSTRESS_API_KEY or OPENAI_API_KEY";
    EXPECT_EQ(error_of("http://user@localhost:8000/v1"),
              "invalid URL http://***@localhost:8000/v1" + why);
    const std::string with_password = error_of("http://user:s3cret@localhost:8000/v1");
    EXPECT_EQ(with_password, "invalid URL http://***@localhost:8000/v1" + why)
        << "not the IPv6 message the two colons used to give";
    EXPECT_EQ(with_password.find("s3cret"), std::string::npos) << "the password is never printed";
    EXPECT_EQ(error_of("https://user:p@ss@api.example.com"),
              "invalid URL https://***@api.example.com" + why)
        << "an '@' in the password: the host is after the last one";
    EXPECT_EQ(error_of("http://u:p@[::1]:8000/v1"), "invalid URL http://***@[::1]:8000/v1" + why);
    EXPECT_EQ(parse_endpoint("http://localhost:8000/v1/models@latest").base_path,
              "/v1/models@latest")
        << "an '@' in the path is not a credential";
}

TEST(ParseEndpoint, QueryStringsAreRejected) {
    EXPECT_EQ(error_of("http://localhost:8000/v1?debug=1"),
              "invalid URL http://localhost:8000/v1?debug=1: query strings (the '?' part) are not "
              "supported");
    EXPECT_EQ(error_of("http://localhost:8000?x"),
              "invalid URL http://localhost:8000?x: query strings (the '?' part) are not "
              "supported")
        << "with no path before it: not taken as part of the port";
}

TEST(ParseEndpoint, AnApiVersionQuerySuggestsTheAzureV1Endpoint) {
    const std::string url =
        "https://r.openai.azure.com/openai/deployments/d?api-version=2024-10-21";
    EXPECT_EQ(error_of(url),
              "invalid URL " + url +
                  ": query strings (the '?' part) are not supported; for Azure OpenAI, use its v1 "
                  "endpoint, which needs no api-version: "
                  "https://<resource>.openai.azure.com/openai/v1");
    const auto v1 = parse_endpoint("https://r.openai.azure.com/openai/v1");
    EXPECT_EQ(v1.host, "r.openai.azure.com");
    EXPECT_EQ(v1.base_path, "/openai/v1");
}

TEST(ParseEndpoint, FragmentsAreRejected) {
    const std::string why =
        ": fragments (the '#' part) are not supported: a server never sees them";
    EXPECT_EQ(error_of("http://localhost:8000/v1#top"),
              "invalid URL http://localhost:8000/v1#top" + why);
    EXPECT_EQ(error_of("http://localhost:8000#top"), "invalid URL http://localhost:8000#top" + why);
    EXPECT_EQ(error_of("http://localhost:8000/v1#a?b"),
              "invalid URL http://localhost:8000/v1#a?b" + why)
        << "a '?' inside the fragment is not a query";
}

TEST(UrlCredentials, AreFoundInTheAuthorityOnly) {
    EXPECT_TRUE(url_has_credentials("http://user@localhost:8000/v1"));
    EXPECT_TRUE(url_has_credentials("https://u:p@ss@host"));
    EXPECT_TRUE(url_has_credentials("http://u:p@[::1]:8000"));
    EXPECT_FALSE(url_has_credentials("http://localhost:8000/v1"));
    EXPECT_FALSE(url_has_credentials("http://localhost:8000/v1/models@latest"));
    EXPECT_FALSE(url_has_credentials("http://localhost?a=b@c"));
    EXPECT_FALSE(url_has_credentials("not a url@all"));
}

TEST(UrlCredentials, AreRedactedWhereverAUrlAppearsInText) {
    EXPECT_EQ(redact_url_credentials("http://user:s3cret@localhost:8000/v1"),
              "http://***@localhost:8000/v1");
    EXPECT_EQ(
        redact_url_credentials(
            "The following argument was not expected: https://u:p@ss@host/v1\nRun with --help"),
        "The following argument was not expected: https://***@host/v1\nRun with --help");
    EXPECT_EQ(redact_url_credentials("a http://a:1@h and http://b:2@k/x"),
              "a http://***@h and http://***@k/x")
        << "every URL in the text";
    EXPECT_EQ(redact_url_credentials("url=\"http://u:s@h\""), "url=\"http://***@h\"");
    for (const char* unchanged : {"http://localhost:8000/v1/models@latest", "no url here",
                                  "mail me@example.com", "http://h?x=a@b"}) {
        EXPECT_EQ(redact_url_credentials(unchanged), unchanged);
    }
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
