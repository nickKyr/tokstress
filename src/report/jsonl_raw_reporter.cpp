#include "tokstress/report/jsonl_raw_reporter.hpp"

#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <type_traits>
#include <variant>

#include "record_fields.hpp"

namespace tokstress::report {

void JsonlRawReporter::on_finish(const stats::RunSummary& summary,
                                 std::span<const stats::RequestRecord> records) {
    std::filesystem::create_directories(output_dir_);
    std::ofstream file(std::filesystem::path(output_dir_) / "raw.jsonl");
    const RecordContext ctx{summary.window_start};
    for (const auto& rec : records) {
        nlohmann::json row = nlohmann::json::object();
        for (const auto& field : kRecordFields) {
            std::visit(
                [&](const auto& value) {
                    if constexpr (!std::is_same_v<std::decay_t<decltype(value)>, std::monostate>) {
                        row[std::string(field.name)] = value;
                    }
                },
                field.value(rec, ctx));
        }
        file << row.dump() << '\n';
    }
}

}  // namespace tokstress::report
