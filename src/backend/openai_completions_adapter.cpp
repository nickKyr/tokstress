#include "tokstress/backend/openai_completions_adapter.hpp"

#include <simdjson.h>

#include <nlohmann/json.hpp>
#include <string>

namespace tokstress::backend {

void OpenAiCompletionsAdapter::build_request(const workload::GeneratedRequest& req,
                                             const std::string& model, std::string_view api_key,
                                             bool request_usage, net::HttpRequest& out) const {
    out.clear();
    out.method = "POST";
    out.target = "/completions";

    std::string prompt;
    for (const auto& m : req.messages) {
        if (!prompt.empty()) {
            prompt += "\n\n";
        }
        prompt += m.role;
        prompt += ": ";
        prompt += m.content;
    }

    nlohmann::json body;
    body["model"] = model;
    body["prompt"] = prompt;
    body["stream"] = true;
    body["max_tokens"] = req.max_output_tokens;
    if (request_usage) {
        body["stream_options"] = {{"include_usage", true}};
    }
    out.body = body.dump();

    out.headers.emplace_back("Content-Type", "application/json");
    out.headers.emplace_back("Accept", "text/event-stream");
    if (!api_key.empty()) {
        out.headers.emplace_back("Authorization", std::string("Bearer ") + std::string(api_key));
    }
}

StreamEvent OpenAiCompletionsAdapter::parse_event(std::string_view data) const {
    StreamEvent ev;
    if (data == "[DONE]") {
        ev.kind = StreamEvent::Kind::Done;
        return ev;
    }
    if (data.find_first_not_of(" \t\r\n") == std::string_view::npos) {
        ev.kind = StreamEvent::Kind::Empty;
        return ev;
    }

    thread_local simdjson::ondemand::parser parser;
    thread_local std::string scratch;
    scratch.assign(data);

    simdjson::ondemand::document doc;
    if (auto err = parser.iterate(scratch).get(doc); err != simdjson::SUCCESS) {
        ev.kind = StreamEvent::Kind::Malformed;
        return ev;
    }

    std::string content;
    bool has_content = false;
    TokenUsage usage;
    bool has_usage = false;

    simdjson::ondemand::object top;
    if (doc.get_object().get(top) != simdjson::SUCCESS) {
        ev.kind = StreamEvent::Kind::Malformed;
        return ev;
    }
    for (auto field_result : top) {
        simdjson::ondemand::field field;
        if (std::move(field_result).get(field) != simdjson::SUCCESS) {
            continue;
        }
        if (field.key() == "choices") {
            simdjson::ondemand::array choices;
            if (field.value().get(choices) != simdjson::SUCCESS) {
                continue;
            }
            for (auto choice_result : choices) {
                simdjson::ondemand::object choice;
                if (std::move(choice_result).get(choice) != simdjson::SUCCESS) {
                    continue;
                }
                for (auto choice_field_result : choice) {
                    simdjson::ondemand::field choice_field;
                    if (std::move(choice_field_result).get(choice_field) != simdjson::SUCCESS) {
                        continue;
                    }
                    if (choice_field.key() == "finish_reason") {
                        std::string_view reason;
                        if (choice_field.value().get(reason) == simdjson::SUCCESS) {
                            ev.finish_reason = finish_reason_from_string(reason);
                        }
                        continue;
                    }
                    if (choice_field.key() != "text") {
                        continue;
                    }
                    // The final legacy-completions chunk is `"text": ""` + finish_reason: no token.
                    std::string_view piece;
                    if (choice_field.value().get(piece) == simdjson::SUCCESS && !piece.empty()) {
                        content.append(piece);
                        has_content = true;
                    }
                }
            }
        } else if (field.key() == "usage") {
            simdjson::ondemand::object usage_obj;
            if (field.value().get(usage_obj) != simdjson::SUCCESS) {
                continue;
            }
            for (auto usage_field_result : usage_obj) {
                simdjson::ondemand::field usage_field;
                if (std::move(usage_field_result).get(usage_field) != simdjson::SUCCESS) {
                    continue;
                }
                const bool is_prompt = (usage_field.key() == "prompt_tokens");
                const bool is_completion = (usage_field.key() == "completion_tokens");
                if (!is_prompt && !is_completion) {
                    continue;
                }
                std::int64_t count = 0;
                if (usage_field.value().get(count) != simdjson::SUCCESS) {
                    continue;
                }
                if (is_prompt) {
                    usage.prompt_tokens = static_cast<std::uint32_t>(count);
                } else {
                    usage.completion_tokens = static_cast<std::uint32_t>(count);
                }
            }
            has_usage = true;
        }
    }

    if (has_usage) {
        ev.kind = StreamEvent::Kind::Usage;
        ev.usage = usage;
    }
    if (has_content) {  // wins over Usage: servers with per-chunk usage send both in every event
        ev.kind = StreamEvent::Kind::Content;
        ev.content = std::move(content);
    }
    return ev;
}

}  // namespace tokstress::backend
