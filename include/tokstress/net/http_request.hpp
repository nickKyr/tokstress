#pragma once

#include <string>
#include <utility>
#include <vector>

namespace tokstress::net {

/// A request ready to serialize onto the wire. Reused across requests on the hot path (cleared
/// and refilled, not reallocated) - see docs/design.md 2.4/2.5.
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
    std::string host;
    std::string port;
    std::string base_path;  ///< e.g. "/v1"; prepended to the adapter's route
    bool use_tls = false;
};

[[nodiscard]] Endpoint parse_endpoint(const std::string& url);

}  // namespace tokstress::net
