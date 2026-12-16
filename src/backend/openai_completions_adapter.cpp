#include "tokstress/backend/openai_completions_adapter.hpp"

#include <simdjson.h>

#include <nlohmann/json.hpp>
#include <string>

#include "openai_stream.hpp"
#include "tokstress/config.hpp"

namespace tokstress::backend {

void OpenAiCompletionsAdapter::build_request(const workload::GeneratedRequest& req,
                                             const std::string& model, std::string_view api_key,
                                             bool request_usage, net::HttpRequest& out) const {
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
    body["prompt"] = std::move(prompt);
    build_openai_request(tokstress::backend_route(tokstress::BackendKind::OpenAiCompletions),
                         std::move(body), req, model, api_key, request_usage, out);
}

StreamEvent OpenAiCompletionsAdapter::parse_event(std::string_view data) const {
    return parse_openai_event(data,
                              [](simdjson::ondemand::field& choice_field, std::string& content) {
                                  // The final legacy-completions chunk is `"text": ""` +
                                  // finish_reason: no token.
                                  if (choice_field.key() == "text") {
                                      append_token(choice_field, content);
                                  }
                              });
}

}  // namespace tokstress::backend
