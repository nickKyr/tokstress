#include "tokstress/report/failure_hint.hpp"

#include <fmt/format.h>

#include <cstdint>
#include <map>
#include <string>
#include <string_view>

#include "tokstress/diagnostics.hpp"
#include "tokstress/net/http_client.hpp"

namespace tokstress::report {

namespace {

[[nodiscard]] std::uint64_t count_of(const std::map<std::uint16_t, std::uint64_t>& by_status,
                                     std::uint16_t status) {
    const auto it = by_status.find(status);
    return it == by_status.end() ? 0 : it->second;
}

/// Failures of every kind except `Cancelled`: a cancelled request (in flight when the run stopped)
/// says nothing about why it failed.
[[nodiscard]] std::uint64_t failures(const std::map<ErrorKind, std::uint64_t>& by_kind) {
    std::uint64_t total = 0;
    for (const auto& [kind, count] : by_kind) {
        total += kind == ErrorKind::Cancelled ? 0 : count;
    }
    return total;
}

/// Of the failures, how many had an HTTP status for which `matches` is true (warm-up too).
template <class Matches>
[[nodiscard]] std::uint64_t http_errors_where(const stats::RunSummary& summary, Matches matches) {
    std::uint64_t total = 0;
    for (const auto* by_status :
         {&summary.http_errors_by_status, &summary.warmup_http_errors_by_status}) {
        for (const auto& [status, count] : *by_status) {
            total += matches(status) ? count : 0;
        }
    }
    return total;
}

/// The run failed (it aborted, or nothing succeeded), and `count` is most of its failures.
[[nodiscard]] bool most_failures(const stats::RunSummary& summary, std::uint64_t count) {
    if (!summary.abort_reason && summary.succeeded > 0) {
        return false;  // a few among successes are the server's business
    }
    const std::uint64_t failed =
        failures(summary.errors_by_kind) + failures(summary.warmup_errors_by_kind);
    return count > 0 && count * 2 > failed;
}

/// "http://host:8000" of `url`: its scheme and authority.
[[nodiscard]] std::string_view origin_of(std::string_view url) {
    const auto scheme_end = url.find("://");
    if (scheme_end == std::string_view::npos) {
        return url;
    }
    const auto end = url.find_first_of("/?#", scheme_end + 3);
    return url.substr(0, end);
}

/// `location` made absolute against the request it answered (`url` + `route`), as a browser
/// would: absolute stays, "//host/x" gets the scheme, "/x" the origin, "x" the directory.
[[nodiscard]] std::string resolve_location(std::string_view location, std::string_view url,
                                           std::string_view route) {
    if (location.find("://") != std::string_view::npos) {
        return std::string(location);
    }
    const std::string_view origin = origin_of(url);
    if (location.starts_with("//")) {
        const auto colon = origin.find(':');
        return std::string(origin.substr(0, colon + 1)) + std::string(location);
    }
    if (location.starts_with('/')) {
        return std::string(origin) + std::string(location);
    }
    std::string request(url);
    while (!request.empty() && request.back() == '/') {
        request.pop_back();
    }
    request += route;
    return request.substr(0, request.rfind('/') + 1) + std::string(location);
}

}  // namespace

std::optional<std::string> redirect_hint(const stats::RunSummary& summary, std::string_view url,
                                         std::string_view route) {
    if (!summary.redirect_location) {
        return std::nullopt;  // a 3xx without a Location (such as 304): nothing to point to
    }
    const std::uint64_t redirects =
        http_errors_where(summary, [](std::uint16_t s) { return s >= 300 && s < 400; });
    if (!most_failures(summary, redirects)) {
        return std::nullopt;
    }
    // Printable again: resolving may have made it longer than the cap.
    const std::string location = printable_text(
        resolve_location(*summary.redirect_location, url, route), net::kMaxLocationChars);
    std::string hint = "hint: the server redirected to " + location;
    if (!route.empty() && location.size() > route.size() && location.ends_with(route)) {
        hint += ": use --url " + location.substr(0, location.size() - route.size());
    }
    return hint;
}

std::optional<std::string> failure_hint(const stats::RunSummary& summary, const RunConfig& config) {
    if (auto hint = redirect_hint(summary, config.url, backend_route(config.backend))) {
        return hint;
    }
    return not_found_hint(summary, config.url);
}

std::optional<std::string> not_found_hint(const stats::RunSummary& summary, std::string_view url) {
    // Only for a run that failed: a few 404s among successes are the server's business.
    if (!summary.abort_reason && summary.succeeded > 0) {
        return std::nullopt;
    }
    // Warm-up counts too: a run can abort before its warm-up ends.
    const std::uint64_t not_found = count_of(summary.http_errors_by_status, 404) +
                                    count_of(summary.warmup_http_errors_by_status, 404);
    const std::uint64_t failed =
        failures(summary.errors_by_kind) + failures(summary.warmup_errors_by_kind);
    if (not_found == 0 || not_found * 2 <= failed) {
        return std::nullopt;
    }
    while (!url.empty() && url.back() == '/') {
        url.remove_suffix(1);
    }
    return fmt::format(
        "hint: the server answered HTTP 404 (not found): check that --url ends in /v1 (e.g. "
        "http://host:8000/v1) and that --model matches a model the server serves (GET {}/models "
        "lists them)",
        url);
}

}  // namespace tokstress::report
