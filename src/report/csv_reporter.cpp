#include "tokstress/report/csv_reporter.hpp"

#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <type_traits>
#include <variant>

#include "csv_field.hpp"
#include "record_fields.hpp"

namespace tokstress::report {

void CsvReporter::on_finish(const stats::RunSummary& summary,
                            std::span<const stats::RequestRecord> records) {
    std::filesystem::create_directories(output_dir_);
    std::ofstream file(std::filesystem::path(output_dir_) / "report.csv");
    for (std::size_t i = 0; i < kRecordFields.size(); ++i) {
        file << (i > 0 ? "," : "") << kRecordFields[i].name;
    }
    file << '\n';
    const RecordContext ctx{summary.window_start};
    for (const auto& rec : records) {
        for (std::size_t i = 0; i < kRecordFields.size(); ++i) {
            if (i > 0) {
                file << ',';
            }
            std::visit(
                [&](const auto& value) {
                    using T = std::decay_t<decltype(value)>;
                    if constexpr (std::is_same_v<T, bool>) {
                        file << (value ? 1 : 0);
                    } else if constexpr (std::is_same_v<T, std::string>) {
                        file << csv_field(value);
                    } else if constexpr (std::is_same_v<T, double>) {
                        // As raw.jsonl writes it: the shortest form that reads back as the same
                        // double (a stream's default 6 digits would round 123456.78 to 123457).
                        file << nlohmann::json(value).dump();
                    } else if constexpr (!std::is_same_v<T, std::monostate>) {
                        file << value;  // empty cell when absent
                    }
                },
                kRecordFields[i].value(rec, ctx));
        }
        file << '\n';
    }
}

}  // namespace tokstress::report
