#pragma once

#include <optional>
#include <string>
#include <string_view>

#include "tokstress/stats/summary.hpp"

namespace tokstress::report {

/// For a run that aborted or in which no request succeeded: a hint on what to check when most of
/// its failures were HTTP 404, i.e. that `url` (the run's --url) ends in /v1 and that --model is a
/// model the server serves. Counts warm-up failures too, and leaves cancelled requests out.
/// `std::nullopt` for a run with successes that did not abort, or for any other failure. Pure.
[[nodiscard]] std::optional<std::string> not_found_hint(const stats::RunSummary& summary,
                                                        std::string_view url);

}  // namespace tokstress::report
