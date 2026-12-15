#pragma once

#include <string>
#include <variant>
#include <vector>

#include "tokstress/config.hpp"

namespace tokstress {

/// The exit codes of the tokstress command.
namespace exit_code {
inline constexpr int kSuccess = 0;
/// The run failed: aborted, no connection at startup, every request failed, an output unwritable.
inline constexpr int kFailure = 1;
/// Nothing ran: a bad flag, a bad config file or an invalid configuration.
inline constexpr int kUsage = 2;
}  // namespace exit_code

/// The command line, parsed. Each setting comes from its flag if given, else from the `--config`
/// file if it has the key, else from the `RunConfig` default. A config file is TOML whose keys
/// are the long flag names without the dashes (`concurrency = 64`, `slo-ttft = "500ms"`).
/// `config.api_key` stays empty: the key comes from the environment only, and a config file that
/// sets it is rejected.
struct CommandLine {
    RunConfig config;
    /// `--write-config FILE`: write `config_file(config)` there instead of running; empty == run.
    std::string write_config;
    /// What parsing changed for the user, for the startup line: the length maxima that
    /// `fit_length_bounds()` raised.
    std::vector<std::string> notes;
    /// Which length maxima the user gave (flag or config-file key), for `config_template()`.
    LengthBoundsGiven given;
};

/// Parsing stopped instead: `--help` or `--version` (`exit_code::kSuccess`) or an error
/// (`exit_code::kUsage`). `output` is the text to print, on stdout if it is a success, else on
/// stderr.
struct CommandLineExit {
    int exit_code = 0;
    std::string output;
};

/// Defines every flag (the only list of settings besides `RunConfig` itself) and parses `argv`
/// and the `--config` file onto a default `RunConfig`.
[[nodiscard]] std::variant<CommandLine, CommandLineExit> parse_command_line(
    int argc, const char* const* argv);

/// The settings of an existing config file, read leniently: keys this version does not know (from
/// an older or newer tokstress) are skipped, not an error. For `tokstress report`, which reads a
/// run's config.toml for its page. Returns the error text if the file cannot be read or parsed.
[[nodiscard]] std::variant<RunConfig, std::string> read_config_file(const std::string& path);

/// Every setting of `config` as a config file that reproduces it when given to `--config`, with
/// each setting's description. Never the API key. An unset setting (no SLO, no seed) is `""`.
/// The record of a run (`<output-dir>/config.toml`): every value as the run used it.
[[nodiscard]] std::string config_file(const RunConfig& config);

/// `config_file(config)` as a file to start from (`--write-config`): a length max the user did
/// not give (`given`) is written commented out, so that editing the mean in the file fits the max
/// to it again (`fit_length_bounds()`) instead of keeping the old one. Read back unedited it gives
/// the same settings.
[[nodiscard]] std::string config_template(const RunConfig& config, LengthBoundsGiven given);

}  // namespace tokstress
