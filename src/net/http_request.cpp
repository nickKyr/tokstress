#include "tokstress/net/http_request.hpp"

#include <stdexcept>

namespace tokstress::net {

Endpoint parse_endpoint(const std::string& url) {
    Endpoint ep;
    std::string rest;
    if (url.rfind("https://", 0) == 0) {
        ep.use_tls = true;
        rest = url.substr(8);
    } else if (url.rfind("http://", 0) == 0) {
        ep.use_tls = false;
        rest = url.substr(7);
    } else {
        throw std::invalid_argument("url must start with http:// or https://: " + url);
    }

    const auto slash = rest.find('/');
    std::string authority = slash == std::string::npos ? rest : rest.substr(0, slash);
    ep.base_path = slash == std::string::npos ? "" : rest.substr(slash);
    if (!ep.base_path.empty() && ep.base_path.back() == '/') {
        ep.base_path.pop_back();
    }

    const auto colon = authority.find(':');
    if (colon == std::string::npos) {
        ep.host = authority;
        ep.port = ep.use_tls ? "443" : "80";
    } else {
        ep.host = authority.substr(0, colon);
        ep.port = authority.substr(colon + 1);
    }
    if (ep.host.empty()) {
        throw std::invalid_argument("url has no host: " + url);
    }
    return ep;
}

}  // namespace tokstress::net
