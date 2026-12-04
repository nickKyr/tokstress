#include "tokstress/report/csv_reporter.hpp"

#include <filesystem>
#include <fstream>

namespace tokstress::report {

namespace {

/// Quotes a field only if it needs it (contains a comma, quote or newline), per RFC 4180.
std::string csv_field(std::string_view s) {
    if (s.find_first_of(",\"\n") == std::string_view::npos) {
        return std::string(s);
    }
    std::string out = "\"";
    for (char c : s) {
        if (c == '"') {
            out += "\"\"";
        } else {
            out += c;
        }
    }
    out += "\"";
    return out;
}

}  // namespace

void CsvReporter::on_finish(const stats::RunSummary& /*summary*/,
                            std::span<const stats::RequestRecord> records) {
    std::filesystem::create_directories(output_dir_);
    std::ofstream file(std::filesystem::path(output_dir_) / "report.csv");
    file << "seq,worker,warmup,truncated,error,http_status,prefix_group,prompt_tokens,"
            "output_tokens,max_output_tokens,finish_reason,tokens_estimated,schedule_delay_ms,"
            "ttft_ms,tpot_ms,e2e_ms,retries,connection_wait_ms,cached_prompt_tokens\n";
    for (const auto& rec : records) {
        file << rec.seq << ',' << rec.worker << ',' << (rec.warmup ? 1 : 0) << ','
             << (rec.truncated ? 1 : 0) << ',' << csv_field(to_string(rec.error)) << ','
             << rec.http_status << ',' << rec.prefix_group << ',' << rec.prompt_tokens << ','
             << rec.output_tokens << ',' << rec.max_output_tokens << ','
             << to_string(rec.effective_finish_reason()) << ',' << (rec.tokens_estimated ? 1 : 0)
             << ',' << tokstress::to_millis(rec.schedule_delay()) << ',';
        if (const auto t = rec.ttft()) {
            file << tokstress::to_millis(*t);
        }
        file << ',';
        if (const auto t = rec.tpot()) {
            file << tokstress::to_millis(*t);
        }
        file << ',';
        if (const auto t = rec.e2e()) {
            file << tokstress::to_millis(*t);
        }
        file << ',' << static_cast<unsigned>(rec.retries) << ','
             << tokstress::to_millis(rec.connection_wait) << ',';
        if (rec.cached_prompt_tokens) {
            file << *rec.cached_prompt_tokens;
        }
        file << '\n';
    }
}

}  // namespace tokstress::report
