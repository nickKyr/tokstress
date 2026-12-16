#include <cstdint>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <variant>
#include <vector>

#include "tokstress/cli.hpp"
#include "tokstress/config.hpp"
#include "tokstress/diagnostics.hpp"
#include "tokstress/engine/engine.hpp"
#include "tokstress/engine/prompt_memory.hpp"
#include "tokstress/engine/sweep_runner.hpp"
#include "tokstress/net/http_request.hpp"
#include "tokstress/report/failure_hint.hpp"
#include "tokstress/report/html_reporter.hpp"
#include "tokstress/report/report_command.hpp"
#include "tokstress/report/run_reporter.hpp"
#include "tokstress/report/sweep_report.hpp"
#include "tokstress/workload/jsonl_replay_workload.hpp"

namespace {

/// Writes `text`, a config file, to `path`; false, with an error printed, if it cannot.
[[nodiscard]] bool write_text_file(const std::string& text, const std::filesystem::path& path) {
    std::ofstream file(path);
    file << text;
    file.close();
    if (!file) {
        std::cerr << tokstress::kErrorPrefix << "cannot write " << path.string() << '\n';
        return false;
    }
    return true;
}

/// `--write-config`: writes the settings and notes what still needs fixing before a run.
[[nodiscard]] int write_config(const tokstress::CommandLine& command_line) {
    // A password must not end up in a file: refuse before writing anything.
    if (tokstress::net::url_has_credentials(command_line.config.url)) {
        try {
            (void)tokstress::net::parse_endpoint(command_line.config.url);
        } catch (const std::invalid_argument& e) {
            std::cerr << tokstress::kErrorPrefix << "--url: " << e.what() << "; nothing written\n";
        }
        return tokstress::exit_code::kUsage;
    }
    if (const auto warning = tokstress::seed_warning(command_line.config)) {
        std::cerr << tokstress::kWarningPrefix << *warning << '\n';
    }
    for (const auto& note : command_line.notes) {
        std::cerr << tokstress::kNotePrefix << note << '\n';
    }
    // A file to start from: a max the user did not give stays free to follow an edited mean.
    if (!write_text_file(tokstress::config_template(command_line.config, command_line.given),
                         command_line.write_config)) {
        return tokstress::exit_code::kFailure;
    }
    std::cerr << tokstress::kNotePrefix << "wrote the configuration to "
              << command_line.write_config << '\n';
    for (const auto& problem : tokstress::validate(command_line.config)) {
        std::cerr << tokstress::kWarningPrefix << "a run needs this fixed: " << problem << '\n';
    }
    return tokstress::exit_code::kSuccess;
}

/// Writes the run's settings, with the seed it uses, to `<output_dir>/config.toml`, so that
/// `--config` on it repeats the run, then runs it. Throws if config.toml cannot be written.
/// What every run of this invocation shares, worked out once before the first.
struct RunInputs {
    std::optional<std::uint64_t> physical;  ///< the memory available; nullopt: unknown
    /// `--dataset`: its rows, loaded once for all of a sweep's steps, and their size.
    std::shared_ptr<const std::vector<tokstress::workload::GeneratedRequest>> dataset;
    std::optional<tokstress::engine::DatasetSize> dataset_size;
};

[[nodiscard]] tokstress::stats::RunSummary run_once(const tokstress::RunConfig& cfg,
                                                    tokstress::report::Reporter& reporter,
                                                    const RunInputs& inputs) {
    using namespace tokstress;
    std::filesystem::create_directories(cfg.output_dir);
    if (!write_text_file(config_file(cfg), std::filesystem::path(cfg.output_dir) / "config.toml")) {
        throw std::runtime_error("cannot write the run's config.toml");
    }
    engine::Engine engine(cfg);
    const auto memory =
        engine::estimate_prompt_memory(cfg, engine::resolve_worker_count(cfg),
                                       inputs.dataset_size ? &*inputs.dataset_size : nullptr);
    engine.set_prompt_limit(engine::make_prompt_limit(cfg, memory, inputs.physical));
    if (inputs.dataset) {
        engine.set_dataset(inputs.dataset);
    }
    return engine.run(reporter);
}

/// A single run: the summary table and the files in --output-dir.
[[nodiscard]] int run_single(const tokstress::RunConfig& cfg, const RunInputs& inputs) {
    using namespace tokstress;
    auto reporter = report::make_run_reporter(/*summary_table=*/true);
    const auto summary = run_once(cfg, reporter, inputs);
    const bool all_failed =
        summary.total_requests > 0 && summary.error_count() == summary.total_requests;
    if (summary.abort_reason) {
        std::cerr << kErrorPrefix << "run aborted: " << *summary.abort_reason << '\n';
    }
    if (summary.abort_reason || all_failed) {
        if (const auto hint = report::not_found_hint(summary, cfg.url)) {
            // The hint starts with "hint: " where it stands alone (the sweep table, the page).
            std::string_view text = *hint;
            if (text.starts_with("hint: ")) {
                text.remove_prefix(std::string_view("hint: ").size());
            }
            std::cerr << kNotePrefix << text << '\n';
        }
        return exit_code::kFailure;
    }
    return exit_code::kSuccess;
}

/// What the sweep will do, and warnings that are better seen before it starts.
void print_sweep_plan(const tokstress::RunConfig& cfg, const std::vector<double>& levels) {
    using namespace tokstress;
    const std::string_view name = engine::level_name(cfg);
    std::string listed;
    for (const double level : levels) {
        listed += (listed.empty() ? "" : ", ") + format_level(level);
    }
    const auto per_step = cfg.warmup + cfg.duration;
    std::cerr << "tokstress: sweep: " << levels.size() << " levels of " << name << " (" << listed
              << "), each " << format_duration(per_step) << " plus up to "
              << format_duration(cfg.drain_timeout) << " drain; at most "
              << format_duration(per_step * static_cast<long>(levels.size()))
              << " plus drain if every level runs\n";
    switch (engine::knee_basis(cfg)) {
        case engine::KneeBasis::Slo:
            std::cerr << "tokstress: sweep: a level passes with goodput >= "
                      << cfg.sweep.min_goodput * 100.0 << "%\n";
            break;
        case engine::KneeBasis::Throughput:
            std::cerr << "tokstress: warning: no --slo-* set, so the knee is where output tok/s "
                         "grows by less than "
                      << cfg.sweep.plateau * 100.0
                      << "% (--sweep-plateau); set SLOs to find the knee by latency\n";
            break;
        case engine::KneeBasis::None:
            std::cerr << "tokstress: warning: no --slo-* set and --sweep-plateau is 0: every "
                         "level runs and there is no knee\n";
            break;
    }
    const RunConfig defaults;
    const bool closed = cfg.mode == LoadMode::ClosedLoop;
    if (closed ? cfg.concurrency != defaults.concurrency : cfg.rate_per_s != defaults.rate_per_s) {
        std::cerr << "tokstress: note: --" << (closed ? "concurrency" : "rate")
                  << " is ignored: --sweep sets it per level\n";
    }
    if (const auto limit = engine::open_file_limit()) {
        if (const auto w = engine::open_file_warning(cfg, levels.back(), *limit)) {
            std::cerr << "tokstress: warning: " << *w << '\n';
        }
    }
}

/// A sweep: one run per level, a line per step, then the table and sweep.json / sweep.csv.
[[nodiscard]] int run_sweep(const tokstress::RunConfig& cfg, const RunInputs& inputs) {
    using namespace tokstress;
    // The sweep's page is rewritten after each level and at the end; a failure is reported once.
    bool page_failed = false;
    const auto write_page = [&cfg, &page_failed](const engine::SweepResult& result, bool complete) {
        const auto error = report::write_sweep_page(result, cfg, complete);
        if (error && !page_failed) {
            std::cerr << "tokstress: warning: " << report::sweep_page_path(cfg).string()
                      << " not written: " << *error << '\n';
        }
        page_failed = page_failed || error.has_value();
        return !error;
    };
    engine::SweepRunner runner(
        cfg,
        [&inputs](const RunConfig& step, const engine::StepInfo& info) {
            // Its report.html is written when its run has ended, before the next level starts.
            auto reporter = report::make_run_reporter(
                /*summary_table=*/false,
                report::SweepStepLink{info.index + 1, info.level, "../report.html"});
            return run_once(step, reporter, inputs);
        },
        [&cfg, &write_page](const engine::SweepResult& so_far, const engine::StepInfo& /*info*/) {
            std::cout << report::format_sweep_step(so_far, cfg) << std::flush;
            // Between two levels, part of no measurement: an interrupted sweep still has a page.
            write_page(so_far, /*complete=*/false);
        });
    print_sweep_plan(cfg, runner.levels());

    // The sweep's own settings: `--config` on them repeats the whole sweep.
    std::filesystem::create_directories(cfg.output_dir);
    if (!write_text_file(tokstress::config_file(cfg),
                         std::filesystem::path(cfg.output_dir) / "config.toml")) {
        return exit_code::kFailure;
    }
    const auto result = runner.run();
    std::cout << report::format_sweep_table(result, cfg) << std::flush;
    report::write_sweep_files(result, cfg);
    const bool page_written = cfg.html && write_page(result, /*complete=*/true);
    if (result.stop == engine::SweepStop::StartupFailed) {
        std::cerr << kErrorPrefix << result.stop_detail.value_or("a sweep step could not start")
                  << '\n';
    }
    if (page_written) {
        std::cout << "report: " << report::sweep_page_path(cfg).string() << " (and one per level)\n"
                  << std::flush;
    }
    return result.failed() ? exit_code::kFailure : exit_code::kSuccess;
}

/// Everything `main` does; any exception that gets out is caught there.
int run(int argc, char** argv) {
    using namespace tokstress;

    // `tokstress report <dir>` has its own arguments: the run's are not parsed at all.
    if (argc >= 2 && std::string_view(argv[1]) == "report") {
        return report::report_command(argc - 1, argv + 1, std::cout, std::cerr);
    }

    auto parsed = parse_command_line(argc, argv);
    if (const auto* stop = std::get_if<CommandLineExit>(&parsed)) {
        if (stop->exit_code == exit_code::kSuccess) {
            std::cout << stop->output;
        } else {
            // A parse error may echo what was typed, such as a URL given without --url.
            std::cerr << net::redact_url_credentials(stop->output);
        }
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
        std::cerr << kErrorPrefix << "invalid configuration:\n";
        for (const auto& p : problems) {
            std::cerr << "  - " << p << '\n';
        }
        return exit_code::kUsage;
    }

    // Before anything starts: prompts that cannot fit in memory are a usage error, not a swap
    // storm. A dataset is checked by its file's size before it is loaded, then by its rows.
    RunInputs inputs;
    inputs.physical = engine::physical_memory_bytes();
    if (cfg.workload == WorkloadKind::JsonlReplay) {
        std::error_code size_error;
        const auto file_bytes = std::filesystem::file_size(cfg.dataset_path, size_error);
        if (!size_error) {  // if not, the loader reports the file
            const auto file_check =
                engine::check_dataset_file(cfg.dataset_path, file_bytes, inputs.physical);
            if (file_check.verdict == engine::MemoryVerdict::Error) {
                std::cerr << kErrorPrefix << file_check.message << '\n';
                return exit_code::kUsage;
            }
        }
        inputs.dataset = workload::JsonlReplayWorkload::load(cfg.dataset_path).rows;
        inputs.dataset_size = engine::dataset_size(*inputs.dataset);
    }
    const engine::MemoryCheck memory_check = engine::check_prompt_memory(
        cfg,
        engine::estimate_prompt_memory(cfg, engine::resolve_worker_count(cfg),
                                       inputs.dataset_size ? &*inputs.dataset_size : nullptr),
        inputs.physical);
    if (memory_check.verdict == engine::MemoryVerdict::Error) {
        std::cerr << kErrorPrefix << memory_check.message << '\n';
        return exit_code::kUsage;
    }

    resolve_seed(cfg);
    // Resolve_seed() on the line above sets it.
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
    std::cerr << "tokstress: " << cfg.url << " model=" << cfg.model << " seed=" << *cfg.seed
              << (cfg.seed_random ? " (random)" : "") << " api_key=" << redact_api_key(cfg.api_key)
              << '\n';
    if (!cfg.extra_body.empty()) {
        std::cerr << "tokstress: extra body: {" << extra_body_members(cfg.extra_body) << "}\n";
    }
    if (cfg.workload == WorkloadKind::Synthetic) {
        std::cerr << kNotePrefix
                  << "prompts are sized at ~4 characters per token; the summary's "
                     "\"input mean\" is the server's count\n";
    }
    for (const auto& note : command_line.notes) {
        std::cerr << kNotePrefix << note << '\n';
    }
    if (memory_check.verdict == engine::MemoryVerdict::Warning) {
        std::cerr << kWarningPrefix << memory_check.message << '\n';
    } else if (memory_check.verdict == engine::MemoryVerdict::Note) {
        std::cerr << kNotePrefix << memory_check.message << '\n';
    }
    if (const auto warning = seed_warning(cfg)) {
        std::cerr << kWarningPrefix << *warning << '\n';
    }

    return cfg.sweep.enabled() ? run_sweep(cfg, inputs) : run_single(cfg, inputs);
}

}  // namespace

int main(int argc, char** argv) {
    // Whatever goes wrong ends in a message and exit code 1, never std::terminate().
    try {
        return run(argc, argv);
    } catch (const std::exception& e) {
        std::cerr << tokstress::kErrorPrefix << e.what() << '\n';
    } catch (...) {
        std::cerr << tokstress::kErrorPrefix << "unknown exception\n";
    }
    return tokstress::exit_code::kFailure;
}
