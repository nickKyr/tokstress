#pragma once

#include <optional>
#include <string>
#include <string_view>

#include "tokstress/config.hpp"
#include "tokstress/stats/summary.hpp"

namespace tokstress::report {

/// For a run that aborted or in which no request succeeded: a hint on what to check when most of
/// its failures were HTTP 404, i.e. that `url` (the run's --url) ends in /v1 and that --model is a
/// model the server serves. Counts warm-up failures too, and leaves cancelled requests out.
/// `std::nullopt` for a run with successes that did not abort, or for any other failure. Pure.
[[nodiscard]] std::optional<std::string> not_found_hint(const stats::RunSummary& summary,
                                                        std::string_view url);

/// The same for a run whose failures were mostly redirects (3xx) with a `Location`: where the
/// server redirected to (made absolute against `url` if it was relative), and `--url` to use
/// instead when the location ends in `route` (what the backend appends to --url). No hint for a
/// 3xx without a `Location`. Pure.
[[nodiscard]] std::optional<std::string> redirect_hint(const stats::RunSummary& summary,
                                                       std::string_view url,
                                                       std::string_view route);

/// The hint for a failed run, if any: the redirect one, else the 404 one.
[[nodiscard]] std::optional<std::string> failure_hint(const stats::RunSummary& summary,
                                                      const RunConfig& config);

}  // namespace tokstress::report
