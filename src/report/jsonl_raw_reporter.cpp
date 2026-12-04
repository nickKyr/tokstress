#include "tokstress/report/jsonl_raw_reporter.hpp"

#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>

#include "tokstress/workload/prompt_hash.hpp"

namespace tokstress::report {

void JsonlRawReporter::on_finish(const stats::RunSummary& /*summary*/,
                                 std::span<const stats::RequestRecord> records) {
    std::filesystem::create_directories(output_dir_);
    std::ofstream file(std::filesystem::path(output_dir_) / "raw.jsonl");
    for (const auto& rec : records) {
        nlohmann::json row = {
            {"seq", rec.seq},
            {"worker", rec.worker},
            {"warmup", rec.warmup},
            {"truncated", rec.truncated},
            {"error", std::string(to_string(rec.error))},
            {"http_status", rec.http_status},
            {"retries", rec.retries},
            {"prefix_group", rec.prefix_group},
            {"prompt_hash", workload::to_hex(rec.prompt_hash)},
            {"prompt_tokens", rec.prompt_tokens},
            {"output_tokens", rec.output_tokens},
            {"max_output_tokens", rec.max_output_tokens},
            {"finish_reason", std::string(to_string(rec.effective_finish_reason()))},
            {"tokens_estimated", rec.tokens_estimated},
            {"connection_wait_ms", tokstress::to_millis(rec.connection_wait)},
            {"schedule_delay_ms", tokstress::to_millis(rec.schedule_delay())},
        };
        if (rec.cached_prompt_tokens) {
            row["cached_prompt_tokens"] = *rec.cached_prompt_tokens;
        }
        if (const auto t = rec.ttft()) {
            row["ttft_ms"] = tokstress::to_millis(*t);
        }
        if (const auto t = rec.tpot()) {
            row["tpot_ms"] = tokstress::to_millis(*t);
        }
        if (const auto t = rec.e2e()) {
            row["e2e_ms"] = tokstress::to_millis(*t);
        }
        file << row.dump() << '\n';
    }
}

}  // namespace tokstress::report
