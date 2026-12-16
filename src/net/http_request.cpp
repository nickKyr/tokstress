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

    // The authority ends at the path, or at a query or fragment with no path before it.
    const auto authority_end = rest.find_first_of("/?#");
    const std::string authority =
        authority_end == std::string::npos ? rest : rest.substr(0, authority_end);
    if (authority.find('@') != std::string::npos) {
        // Not the URL as given: it would print the password.
        invalid(redact_url_credentials(url),
                "credentials in the URL (user@ or user:password@) are not supported; pass the API "
                "key in TOKSTRESS_API_KEY or OPENAI_API_KEY");
    }
    const std::string_view after_authority = authority_end == std::string::npos
                                                 ? std::string_view{}
                                                 : std::string_view(rest).substr(authority_end);
    // A '?' after the '#' is part of the fragment, not a query.
    const std::string_view before_fragment = after_authority.substr(0, after_authority.find('#'));
    if (const auto question = before_fragment.find('?'); question != std::string_view::npos) {
        std::string why = "query strings (the '?' part) are not supported";
        if (before_fragment.find("api-version", question) != std::string_view::npos) {
            why +=
                "; for Azure OpenAI, use its v1 endpoint, which needs no api-version: "
                "https://<resource>.openai.azure.com/openai/v1";
        }
        invalid(url, why);
    }
    if (after_authority.find('#') != std::string_view::npos) {
        invalid(url, "fragments (the '#' part) are not supported: a server never sees them");
    }
    ep.base_path = std::string(after_authority);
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

namespace {

/// Where the authority that starts at `from` ends: at its path, query or fragment, or where the
/// URL itself ends in running text.
std::size_t authority_end(std::string_view text, std::size_t from) {
    const auto end = text.find_first_of("/?# \t\r\n\"'<>", from);
    return end == std::string_view::npos ? text.size() : end;
}

}  // namespace

bool url_has_credentials(std::string_view url) {
    const auto scheme_end = url.find("://");
    if (scheme_end == std::string_view::npos) {
        return false;
    }
    const auto from = scheme_end + 3;
    return url.substr(from, authority_end(url, from) - from).find('@') != std::string_view::npos;
}

std::string redact_url_credentials(std::string text) {
    for (auto scheme_end = text.find("://"); scheme_end != std::string::npos;
         scheme_end = text.find("://", scheme_end + 3)) {
        const auto from = scheme_end + 3;
        const auto end = authority_end(text, from);
        const auto at = std::string_view(text).substr(from, end - from).rfind('@');
        if (at != std::string_view::npos) {
            text.replace(from, at, "***");  // the host after the last '@' stays
        }
    }
    return text;
}

std::string host_and_port(const Endpoint& endpoint) {
    const bool ipv6 = endpoint.host.find(':') != std::string::npos;
    return (ipv6 ? "[" + endpoint.host + "]" : endpoint.host) + ":" + endpoint.port;
}

}  // namespace tokstress::net
