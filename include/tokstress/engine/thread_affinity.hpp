#pragma once

#include <cstddef>
#include <optional>
#include <span>
#include <string>

namespace tokstress::engine {

/// True where `pin_current_thread` works (Linux).
[[nodiscard]] bool thread_pinning_supported() noexcept;

/// The CPU for thread `index`: the `index`-th allowed one, wrapping around. `allowed` must not be
/// empty.
[[nodiscard]] std::size_t select_cpu(std::span<const std::size_t> allowed, std::size_t index);

/// Pins the calling thread to `select_cpu(CPUs it may run on, index)`, which respects cpusets and
/// `taskset`. Returns an error message on failure, nullopt on success.
[[nodiscard]] std::optional<std::string> pin_current_thread(std::size_t index);

}  // namespace tokstress::engine
