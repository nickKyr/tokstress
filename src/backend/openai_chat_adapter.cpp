#include "tokstress/backend/openai_chat_adapter.hpp"

#include <simdjson.h>

#include <nlohmann/json.hpp>
#include <string>

#include "openai_stream.hpp"
#include "tokstress/config.hpp"

namespace tokstress::backend {

void OpenAiChatAdapter::build_request(const workload::GeneratedRequest& req,
                                      const std::string& model, std::string_view api_key,
                                      bool request_usage, net::HttpRequest& out) const {
    nlohmann::json body;
    auto& messages = body["messages"] = nlohmann::json::array();
    for (const auto& m : req.messages) {
        messages.push_back({{"role", m.role}, {"content", m.content}});
    }
    build_openai_request(tokstress::backend_route(tokstress::BackendKind::OpenAiChat),
                         std::move(body), req, model, api_key, request_usage, out);
}

StreamEvent OpenAiChatAdapter::parse_event(std::string_view data) const {
    return parse_openai_event(
        data, [](simdjson::ondemand::field& choice_field, std::string& content) {
            if (choice_field.key() != "delta") {
                return;
            }
            // Reasoning is generated output (`completion_tokens` includes it), so it is a token
            // like any other.
            for_each_field(choice_field.value(), [&](simdjson::ondemand::field& delta_field) {
                if (delta_field.key() == "content" || delta_field.key() == "reasoning_content" ||
                    delta_field.key() == "reasoning") {
                    append_token(delta_field, content);
                }
            });
        });
}

}  // namespace tokstress::backend
