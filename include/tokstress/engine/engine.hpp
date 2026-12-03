#pragma once

#include <memory>
#include <optional>
#include <stdexcept>
#include <string>

#include "tokstress/backend/backend_adapter.hpp"
#include "tokstress/config.hpp"
#include "tokstress/report/reporter.hpp"
#include "tokstress/stats/summary.hpp"

namespace tokstress::engine {

/// The run never started: pre-warm was on and could not open a single connection.
class StartupError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

/// A warning if `max_connections` (0 == unlimited) does not split evenly over `workers`, nullopt
/// otherwise. Each worker owns its share, so an uneven split means uneven capacity.
[[nodiscard]] std::optional<std::string> connection_split_warning(unsigned max_connections,
                                                                  unsigned workers);

/// Orchestrates one run: resolves the worker count, builds each worker's `WorkloadSource` and
/// `ArrivalProcess`, runs them on their own threads, ticks the progress reporter, then merges
/// results and reports them (docs/design.md 2.9). Assumes `config` has already passed
/// `tokstress::validate()`.
class Engine {
public:
    explicit Engine(RunConfig config);

    /// Throws `StartupError` if pre-warm is enabled and opens no connection on any worker. A run
    /// cut short by `max_consecutive_errors` still returns (and reports) its partial results,
    /// with `RunSummary::abort_reason` set.
    [[nodiscard]] stats::RunSummary run(report::Reporter& reporter);

private:
    /// `--workers`, or its default.
    [[nodiscard]] unsigned requested_workers() const;
    /// The number that runs: at most `max_connections`.
    [[nodiscard]] unsigned resolve_workers() const;

    RunConfig config_;
    std::unique_ptr<backend::BackendAdapter> backend_;
};

}  // namespace tokstress::engine
