#include <gtest/gtest.h>

#include "tokstress/net/http_request.hpp"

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
