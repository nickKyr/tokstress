#include "tokstress/report/progress_reporter.hpp"

#include <fmt/format.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <iostream>

namespace tokstress::report {

std::string format_progress_line(const ProgressSnapshot& snapshot) {
    const double shown_elapsed =
        snapshot.draining ? std::min(snapshot.elapsed_s, snapshot.total_s) : snapshot.elapsed_s;
    std::string line = fmt::format("[{:6.1f}s / {:6.1f}s]", shown_elapsed, snapshot.total_s);
    if (snapshot.draining) {
        line += fmt::format(" drain {:4.1f}s", snapshot.drain_elapsed_s);
        if (snapshot.drain_timeout_s > 0.0) {  // 0 == no limit
            line += fmt::format(" / {:.1f}s", snapshot.drain_timeout_s);
        }
    }
    line +=
        fmt::format(" started={:<6} completed={:<6} errors={:<4} tokens={:<8}", snapshot.started,
                    snapshot.completed, snapshot.errors, snapshot.output_tokens);
    return line;
}

void ProgressReporter::on_run_start(const RunConfig& config) {
    enabled_ = config.progress && (::isatty(::fileno(stdout)) != 0);
}

void ProgressReporter::on_progress(const ProgressSnapshot& snapshot) {
    if (!enabled_) {
        return;
    }
    fmt::print(stderr, "\r{}", format_progress_line(snapshot));
    std::cerr.flush();
}

void ProgressReporter::on_finish(const stats::RunSummary& /*summary*/,
                                 std::span<const stats::RequestRecord> /*records*/) {
    if (enabled_) {
        fmt::print(stderr, "\n");
    }
}

}  // namespace tokstress::report
