#pragma once

#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "tokstress/config.hpp"
#include "tokstress/engine/sweep_runner.hpp"
#include "tokstress/report/report_data.hpp"
#include "tokstress/report/reporter.hpp"

namespace tokstress::report {

/// Writes a run's report.html (docs/design.md 10.1). `make_run_reporter()` adds it last, so it runs
/// after the engine has stopped and every other output is written. A page that cannot be built or
/// written costs one warning on stderr and nothing else: `on_finish()` never throws, and no
/// half-written file is left. Off with `RunConfig::html == false` (`--no-html`).
class HtmlReporter final : public Reporter {
public:
    /// For a sweep level: which one it is, for the link back to the sweep's page. Its path is then
    /// not printed (the sweep prints one line for all its pages).
    explicit HtmlReporter(std::optional<SweepStepLink> sweep_step = std::nullopt)
        : sweep_step_(std::move(sweep_step)) {}

    void on_run_start(const RunConfig& config) override;
    void on_finish(const stats::RunSummary& summary,
                   std::span<const stats::RequestRecord> records) override;

private:
    RunConfig config_;
    std::string config_toml_;
    std::optional<SweepStepLink> sweep_step_;
};

/// Writes `text` to `path` through `<path>.tmp` and a rename, so that `path` is never half
/// written; throws `std::runtime_error` if it cannot, after removing the temporary file.
void write_file_atomically(const std::filesystem::path& path, std::string_view text);

/// Where a sweep's report.html goes: `base.output_dir`.
[[nodiscard]] std::filesystem::path sweep_page_path(const RunConfig& base);

/// Writes a sweep's report.html (`sweep_page_path`): after each level with `complete` false, and
/// once more at the end. Never throws: returns why it could not, for the caller to warn once for
/// the whole sweep. Does nothing if `base.html` is off.
[[nodiscard]] std::optional<std::string> write_sweep_page(const engine::SweepResult& result,
                                                          const RunConfig& base, bool complete);

}  // namespace tokstress::report
