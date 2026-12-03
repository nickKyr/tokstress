#pragma once

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

#include "tokstress/workload/workload_source.hpp"

namespace tokstress::workload {

/// Replays chat messages from a JSONL file. Accepts either
/// `{"messages": [{"role", "content"}, ...]}` or ShareGPT-style
/// `{"conversations": [{"from", "value"}, ...]}` ("human"/"gpt"/"system" map to
/// "user"/"assistant"/"system"). A row that fails to parse, or has no usable messages, is
/// skipped and counted rather than treated as fatal (docs/design.md 2.2, 6).
class JsonlReplayWorkload final : public WorkloadSource {
public:
    /// Loads the file into memory once. Throws std::runtime_error if it cannot be opened or
    /// contains zero usable rows.
    struct Loaded {
        std::shared_ptr<const std::vector<GeneratedRequest>> rows;
        std::size_t skipped = 0;
    };
    [[nodiscard]] static Loaded load(const std::string& path);

    /// Per-worker instance over rows already loaded (and shared, read-only) by `load()` - so the
    /// file is parsed once regardless of worker count (docs/design.md 2.2: "Shared immutable
    /// data... held by shared_ptr<const T>").
    explicit JsonlReplayWorkload(std::shared_ptr<const std::vector<GeneratedRequest>> rows)
        : rows_(std::move(rows)) {}

    /// Convenience constructor for standalone use/tests: loads and owns its own copy.
    explicit JsonlReplayWorkload(const std::string& path) : rows_(load(path).rows) {}

    [[nodiscard]] GeneratedRequest next(std::uint64_t seq) override;
    [[nodiscard]] bool is_deterministic() const override { return true; }

    [[nodiscard]] std::size_t loaded_rows() const noexcept { return rows_->size(); }

private:
    std::shared_ptr<const std::vector<GeneratedRequest>> rows_;
};

}  // namespace tokstress::workload
