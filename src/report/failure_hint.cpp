#include "tokstress/report/failure_hint.hpp"

#include <fmt/format.h>

#include <cstdint>
#include <map>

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

}  // namespace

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
