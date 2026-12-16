#pragma once

#include <cstddef>

namespace tokstress::net {

/// The most a response line may hold before its LF (the status line, a header, a chunk-size line
/// or a trailer). Real servers send lines of well under 8 KiB; a longer one is malformed, so a
/// server that never ends a line cannot grow the buffer until a timeout fires.
inline constexpr std::size_t kMaxLineBytes = std::size_t{64} << 10U;

/// The most the status line and headers may hold together, line endings included.
inline constexpr std::size_t kMaxHeaderBytes = std::size_t{64} << 10U;

}  // namespace tokstress::net
