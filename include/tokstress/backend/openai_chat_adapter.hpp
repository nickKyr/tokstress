#pragma once

#include "tokstress/backend/backend_adapter.hpp"

namespace tokstress::backend {

/// OpenAI Chat Completions streaming format: `POST {base}/chat/completions`, SSE body, final
/// `data: [DONE]`. `stream_options.include_usage` is requested whenever `request_usage` is true
/// so the server reports exact token counts (docs/design.md decision 1, section 2.4).
class OpenAiChatAdapter final : public BackendAdapter {
public:
    void build_request(const workload::GeneratedRequest& req, const std::string& model,
                       std::string_view api_key, bool request_usage,
                       net::HttpRequest& out) const override;

    [[nodiscard]] StreamEvent parse_event(std::string_view data) const override;
};

}  // namespace tokstress::backend
