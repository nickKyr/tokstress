#include "tokstress/net/http_request.hpp"

#include <charconv>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>

namespace tokstress::net {

namespace {

[[noreturn]] void invalid(const std::string& url, std::string_view why) {
    throw std::invalid_argument("invalid URL " + url + ": " + std::string(why));
}

/// `text` as a port, 1-65535, in decimal without leading zeros.
std::string parse_port(const std::string& url, std::string_view text) {
    if (text.empty()) {
        invalid(url, "the port is empty");
    }
    unsigned value = 0;
    const auto* const end = text.data() + text.size();
    // NOLINTNEXTLINE(bugprone-suspicious-stringview-data-usage): given the end pointer
    const auto [ptr, ec] = std::from_chars(text.data(), end, value);
    if (ec != std::errc{} || ptr != end || value == 0 || value > 65535) {
        invalid(url, "the port must be a number from 1 to 65535, not '" + std::string(text) + "'");
    }
    return std::to_string(value);
}

}  // namespace

Endpoint parse_endpoint(const std::string& url) {
    Endpoint ep;
    std::string rest;
    if (url.starts_with("https://")) {
        ep.use_tls = true;
        rest = url.substr(8);
    } else if (url.starts_with("http://")) {
        ep.use_tls = false;
        rest = url.substr(7);
    } else {
        throw std::invalid_argument("url must start with http:// or https://: " + url);
    }

    const auto slash = rest.find('/');
    const std::string authority = slash == std::string::npos ? rest : rest.substr(0, slash);
    ep.base_path = slash == std::string::npos ? "" : rest.substr(slash);
    if (!ep.base_path.empty() && ep.base_path.back() == '/') {
        ep.base_path.pop_back();
    }

    // What follows the host: nothing, or ":port".
    std::string_view after_host;
    if (authority.starts_with('[')) {
        const auto close = authority.find(']');
        if (close == std::string::npos) {
            invalid(url, "an IPv6 address must end with ']'");
        }
        ep.host = authority.substr(1, close - 1);
        if (ep.host.find('%') != std::string::npos) {
            invalid(url,
                    "IPv6 zone IDs (the '%' part) are not supported; use an address without one");
        }
        after_host = std::string_view(authority).substr(close + 1);
        if (!after_host.empty() && after_host.front() != ':') {
            invalid(url, "only ':port' may follow the ']' of an IPv6 address");
        }
    } else {
        const auto colon = authority.find(':');
        if (colon != std::string::npos && authority.find(':', colon + 1) != std::string::npos) {
            invalid(url, "an IPv6 address must be in brackets, e.g. http://[::1]:8000/v1");
        }
        ep.host = authority.substr(0, colon);
        if (colon != std::string::npos) {
            after_host = std::string_view(authority).substr(colon);
        }
    }
    if (ep.host.empty()) {
        invalid(url, "no host");
    }
    if (after_host.empty()) {
        ep.port = ep.use_tls ? "443" : "80";
    } else {
        ep.port = parse_port(url, after_host.substr(1));
    }
    return ep;
}

std::string host_and_port(const Endpoint& endpoint) {
    const bool ipv6 = endpoint.host.find(':') != std::string::npos;
    return (ipv6 ? "[" + endpoint.host + "]" : endpoint.host) + ":" + endpoint.port;
}

}  // namespace tokstress::net
