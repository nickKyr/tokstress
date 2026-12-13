#include "tokstress/report/html_reporter.hpp"

#include <cstdio>
#include <exception>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <system_error>

#include "tokstress/cli.hpp"
#include "tokstress/report/html_page.hpp"

namespace tokstress::report {

namespace {

constexpr std::string_view kFileName = "report.html";

[[nodiscard]] std::string generator() {
    return std::string("tokstress ") + TOKSTRESS_VERSION;
}

void warn(const std::filesystem::path& path, std::string_view reason) {
    std::cerr << "tokstress: warning: " << path.string() << " not written: " << reason << '\n';
}

}  // namespace

void write_file_atomically(const std::filesystem::path& path, std::string_view text) {
    std::filesystem::path tmp = path;
    tmp += ".tmp";
    try {
        {
            std::ofstream file(tmp, std::ios::binary | std::ios::trunc);
            file.write(text.data(), static_cast<std::streamsize>(text.size()));
            file.close();
            if (!file) {
                throw std::runtime_error("cannot write " + tmp.string());
            }
        }
        std::filesystem::rename(tmp, path);
    } catch (...) {
        std::error_code ignored;
        std::filesystem::remove(tmp, ignored);
        throw;
    }
}

void HtmlReporter::on_run_start(const RunConfig& config) {
    config_ = config;
    // The same text as the run's config.toml, which main.cpp writes with the same function.
    config_toml_ = config.html ? config_file(config) : std::string();
}

void HtmlReporter::on_finish(const stats::RunSummary& summary,
                             std::span<const stats::RequestRecord> records) {
    if (!config_.html) {
        return;
    }
    const auto path = std::filesystem::path(config_.output_dir) / kFileName;
    // Whatever goes wrong here, the run's results, exit code and other outputs stand (spec 3.4).
    try {
        const auto data = build_run_report({config_,
                                            summary,
                                            config_toml_,
                                            {utc_timestamp_now(), generator()},
                                            sweep_step_,
                                            visit_records(records, summary.window_start)});
        write_file_atomically(path, render_html(data));
        if (!sweep_step_) {
            std::cout << "report: " << path.string() << '\n' << std::flush;
        }
    } catch (const std::exception& e) {
        warn(path, e.what());
    } catch (...) {
        warn(path, "unknown error");
    }
}

std::filesystem::path sweep_page_path(const RunConfig& base) {
    return std::filesystem::path(base.output_dir) / kFileName;
}

std::optional<std::string> write_sweep_page(const engine::SweepResult& result,
                                            const RunConfig& base, bool complete) {
    if (!base.html) {
        return std::nullopt;
    }
    try {
        const auto data = build_sweep_report(result, base, config_file(base),
                                             {utc_timestamp_now(), generator()}, complete);
        write_file_atomically(sweep_page_path(base), render_html(data));
        return std::nullopt;
    } catch (const std::exception& e) {
        return std::string(e.what());
    } catch (...) {
        return std::string("unknown error");
    }
}

}  // namespace tokstress::report
