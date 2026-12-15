#pragma once

#include <string>
#include <string_view>

namespace tokstress {

/// What tokstress writes to stderr is one of three levels, each line starting with its prefix:
/// an error (nothing more happens, or the run failed), a warning (the run goes on, but something
/// may be off) or a note (for information). The startup lines that describe the run, the
/// progress line and the summary on stdout have their own forms.
inline constexpr std::string_view kErrorPrefix = "tokstress: error: ";
inline constexpr std::string_view kWarningPrefix = "tokstress: warning: ";
inline constexpr std::string_view kNotePrefix = "tokstress: note: ";

/// A command-line parse error as tokstress prints it: `message` (CLI11's, which may already start
/// with "tokstress: ") after the error prefix, then a pointer to --help. Ends in a newline.
[[nodiscard]] inline std::string usage_error_message(std::string_view message) {
    constexpr std::string_view self = "tokstress: ";
    if (message.starts_with(self)) {
        message.remove_prefix(self.size());
    }
    while (!message.empty() && (message.back() == '\n' || message.back() == ' ')) {
        message.remove_suffix(1);
    }
    std::string out(kErrorPrefix);
    out.append(message).append("\nRun with --help for more information.\n");
    return out;
}

}  // namespace tokstress
