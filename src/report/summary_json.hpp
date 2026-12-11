#pragma once

#include <nlohmann/json.hpp>
#include <string_view>

#include "tokstress/stats/summary.hpp"

// Private to the library: shared by the reporters that write a run's summary as JSON.

namespace tokstress::report {

/// The `summary.json` document of a run (README "summary.json"); `extra_body` is
/// `RunConfig::extra_body`, written back as an object. `sweep.json` embeds it once per step.
[[nodiscard]] nlohmann::json summary_json(const stats::RunSummary& summary,
                                          std::string_view extra_body);

}  // namespace tokstress::report
