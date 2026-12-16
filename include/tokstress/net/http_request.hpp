#pragma once

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tokstress::net {

/// A request ready to serialize onto the wire. Reused across requests on the hot path (cleared
/// and refilled, not reallocated).
struct HttpRequest {
    std::string method = "POST";
    std::string target;  ///< path + query, e.g. "/v1/chat/completions"
    std::vector<std::pair<std::string, std::string>> headers;
    std::string body;

    void clear() {
        target.clear();
        headers.clear();
        body.clear();
    }
};

/// Where to connect: parsed once from `RunConfig::url` at startup.
struct Endpoint {
    std::string host;       ///< a name, an IPv4 address, or an IPv6 address without brackets
    std::string port;       ///< 1-65535, in decimal
    std::string base_path;  ///< e.g. "/v1"; prepended to the adapter's route
    bool use_tls = false;
};

/// Parses `http[s]://host[:port][/path]`, the host a name, an IPv4 address or an IPv6 address in
/// brackets (`http://[::1]:8000/v1`). Throws `std::invalid_argument`, "invalid URL ...: <why>",
/// for anything else: no host, an empty or unusable port (not a number, 0, above 65535), an IPv6
/// address without brackets, or with a zone ID (`[fe80::1%25eth0]`), credentials (`user@`, shown
/// masked), a query string or a fragment, none of which is supported.
[[nodiscard]] Endpoint parse_endpoint(const std::string& url);

/// Whether `url` has credentials in it (`user@` or `user:password@` before the host).
[[nodiscard]] bool url_has_credentials(std::string_view url);

/// `text` with the credentials of every URL in it (`scheme://user:password@host`) replaced by
/// `***`, for messages that might echo a URL as typed.
[[nodiscard]] std::string redact_url_credentials(std::string text);

/// `host:port` as the `Host` header writes it: an IPv6 address in brackets.
[[nodiscard]] std::string host_and_port(const Endpoint& endpoint);

}  // namespace tokstress::net
