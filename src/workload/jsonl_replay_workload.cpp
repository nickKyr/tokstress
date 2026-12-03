#include "tokstress/workload/jsonl_replay_workload.hpp"

#include <fstream>
#include <nlohmann/json.hpp>
#include <stdexcept>

namespace tokstress::workload {

namespace {

[[nodiscard]] std::string map_sharegpt_role(const std::string& from) {
    if (from == "human") {
        return "user";
    }
    if (from == "gpt") {
        return "assistant";
    }
    return from;  // "system" and anything else passes through unchanged
}

[[nodiscard]] bool try_parse_messages(const nlohmann::json& obj, GeneratedRequest& out) {
    if (const auto it = obj.find("messages"); it != obj.end() && it->is_array()) {
        for (const auto& m : *it) {
            if (!m.is_object() || !m.contains("role") || !m.contains("content") ||
                !m["role"].is_string() || !m["content"].is_string()) {
                return false;
            }
            out.messages.push_back(
                ChatMessage{m["role"].get<std::string>(), m["content"].get<std::string>()});
        }
        return !out.messages.empty();
    }
    if (const auto it = obj.find("conversations"); it != obj.end() && it->is_array()) {
        for (const auto& turn : *it) {
            if (!turn.is_object() || !turn.contains("from") || !turn.contains("value") ||
                !turn["from"].is_string() || !turn["value"].is_string()) {
                return false;
            }
            out.messages.push_back(ChatMessage{map_sharegpt_role(turn["from"].get<std::string>()),
                                               turn["value"].get<std::string>()});
        }
        return !out.messages.empty();
    }
    return false;
}

}  // namespace

JsonlReplayWorkload::Loaded JsonlReplayWorkload::load(const std::string& path) {
    std::ifstream file(path);
    if (!file.is_open()) {
        throw std::runtime_error("cannot open dataset file: " + path);
    }
    auto rows = std::make_shared<std::vector<GeneratedRequest>>();
    std::size_t skipped = 0;
    std::string line;
    while (std::getline(file, line)) {
        if (line.find_first_not_of(" \t\r\n") == std::string::npos) {
            continue;  // blank lines are not errors
        }
        const auto parsed = nlohmann::json::parse(line, nullptr, false);
        GeneratedRequest req;
        if (parsed.is_discarded() || !parsed.is_object() || !try_parse_messages(parsed, req)) {
            ++skipped;
            continue;
        }
        if (const auto it = parsed.find("max_output_tokens");
            it != parsed.end() && it->is_number_unsigned()) {
            req.max_output_tokens = it->get<std::uint32_t>();
        }
        rows->push_back(std::move(req));
    }
    if (rows->empty()) {
        throw std::runtime_error("dataset file has no usable rows: " + path);
    }
    return Loaded{std::move(rows), skipped};
}

GeneratedRequest JsonlReplayWorkload::next(std::uint64_t seq) {
    return (*rows_)[seq % rows_->size()];
}

}  // namespace tokstress::workload
