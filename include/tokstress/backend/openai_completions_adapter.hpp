#pragma once

#include "tokstress/backend/backend_adapter.hpp"

namespace tokstress::backend {

/// Legacy OpenAI Completions streaming format: `POST {base}/completions`, a flat `prompt`
/// string instead of a messages array, `choices[].text` deltas instead of `delta.content`
/// (docs/design.md 2.4).
class OpenAiCompletionsAdapter final : public BackendAdapter {
public:
    void build_request(const workload::GeneratedRequest& req, const std::string& model,
                       std::string_view api_key, bool request_usage,
                       net::HttpRequest& out) const override;

    [[nodiscard]] StreamEvent parse_event(std::string_view data) const override;
};

}  // namespace tokstress::backend
