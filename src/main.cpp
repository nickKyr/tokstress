#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <variant>

#include "tokstress/cli.hpp"
#include "tokstress/config.hpp"
#include "tokstress/engine/engine.hpp"
#include "tokstress/report/csv_reporter.hpp"
#include "tokstress/report/json_summary_reporter.hpp"
#include "tokstress/report/jsonl_raw_reporter.hpp"
#include "tokstress/report/multi_reporter.hpp"
#include "tokstress/report/progress_reporter.hpp"
#include "tokstress/report/stdout_table_reporter.hpp"

namespace {

/// Writes `config` as a config file to `path`; false, with an error printed, if it cannot.
[[nodiscard]] bool write_config_file(const tokstress::RunConfig& config,
                                     const std::filesystem::path& path) {
    std::ofstream file(path);
    file << tokstress::config_file(config);
    file.close();
    if (!file) {
        std::cerr << "error: cannot write " << path.string() << '\n';
        return false;
    }
    return true;
}

/// `--write-config`: writes the settings and notes what still needs fixing before a run.
[[nodiscard]] int write_config(const tokstress::CommandLine& command_line) {
    if (!write_config_file(command_line.config, command_line.write_config)) {
        return tokstress::exit_code::kFailure;
    }
    std::cerr << "tokstress: wrote the configuration to " << command_line.write_config << '\n';
    for (const auto& problem : tokstress::validate(command_line.config)) {
        std::cerr << "  note: a run needs this fixed: " << problem << '\n';
    }
    return tokstress::exit_code::kSuccess;
}

}  // namespace

int main(int argc, char** argv) {
    using namespace tokstress;

    auto parsed = parse_command_line(argc, argv);
    if (const auto* stop = std::get_if<CommandLineExit>(&parsed)) {
        (stop->exit_code == exit_code::kSuccess ? std::cout : std::cerr) << stop->output;
        return stop->exit_code;
    }
    auto& command_line = std::get<CommandLine>(parsed);
    if (!command_line.write_config.empty()) {
        return write_config(command_line);
    }
    RunConfig& cfg = command_line.config;
    cfg.api_key = read_api_key_from_env();

    const auto problems = validate(cfg);
    if (!problems.empty()) {
        std::cerr << "invalid configuration:\n";
        for (const auto& p : problems) {
            std::cerr << "  - " << p << '\n';
        }
        return exit_code::kUsage;
    }

    resolve_seed(cfg);
    std::cerr << "tokstress: " << cfg.url << " model=" << cfg.model << " seed=" << *cfg.seed
              << (cfg.seed_random ? " (random)" : "") << " api_key=" << redact_api_key(cfg.api_key)
              << '\n';
    if (!cfg.extra_body.empty()) {
        std::cerr << "tokstress: extra body: {" << extra_body_members(cfg.extra_body) << "}\n";
    }

    try {
        report::MultiReporter reporter;
        reporter.add(std::make_unique<report::ProgressReporter>());
        reporter.add(std::make_unique<report::StdoutTableReporter>());
        reporter.add(std::make_unique<report::JsonSummaryReporter>());
        reporter.add(std::make_unique<report::JsonlRawReporter>());
        reporter.add(std::make_unique<report::CsvReporter>());

        // The settings of this run, with the seed it uses: `--config` on it repeats the run.
        std::filesystem::create_directories(cfg.output_dir);
        if (!write_config_file(cfg, std::filesystem::path(cfg.output_dir) / "config.toml")) {
            return exit_code::kFailure;
        }

        engine::Engine engine(cfg);
        const auto summary = engine.run(reporter);
        if (summary.abort_reason) {
            std::cerr << "error: run aborted: " << *summary.abort_reason << '\n';
            return exit_code::kFailure;
        }
        const bool all_failed =
            summary.total_requests > 0 && summary.error_count() == summary.total_requests;
        return all_failed ? exit_code::kFailure : exit_code::kSuccess;
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << '\n';
        return exit_code::kFailure;
    }
}
