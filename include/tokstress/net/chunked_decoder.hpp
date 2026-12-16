#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

namespace tokstress::net {

/// Decodes an HTTP/1.1 chunked body (RFC 9112 7.1) from bytes fed in any pieces. Chunk data is
/// passed on as it arrives, never collected: whatever a chunk's size, the decoder holds at most
/// one unfinished framing line (a chunk-size line or a trailer), of at most `kMaxLineBytes`: a
/// longer one is malformed. Lines end in CRLF or, from lenient servers, a bare LF. Chunk
/// extensions and trailers are read and ignored.
class ChunkedDecoder {
public:
    /// The most hex digits a chunk size may have: 16 cover any 64-bit size, so the counting down
    /// can never wrap around.
    static constexpr std::size_t kMaxSizeDigits = 16;

    enum class Status {
        NeedMore,   ///< everything fed so far was used; the body is not finished
        Done,       ///< the last chunk and its trailers have ended; the rest was not used
        Malformed,  ///< the framing is broken; nothing more will be accepted
    };

    /// Consumes `bytes`, calling `on_data` with each piece of chunk data (never empty). After
    /// Done or Malformed, further calls return the same status and consume nothing.
    Status feed(std::string_view bytes, const std::function<void(std::string_view)>& on_data);

    [[nodiscard]] Status status() const noexcept { return status_; }

    /// What the decoder holds between calls: an unfinished framing line, never chunk data, and
    /// never more than `kMaxLineBytes`.
    [[nodiscard]] std::size_t buffered_bytes() const noexcept { return line_.size(); }

private:
    enum class State { SizeLine, Data, DataCr, DataLf, Trailer };

    /// A complete chunk-size line (without its line ending): the size, or Malformed.
    void on_size_line();

    State state_ = State::SizeLine;
    Status status_ = Status::NeedMore;
    std::string line_;             ///< the unfinished framing line
    std::uint64_t remaining_ = 0;  ///< chunk data still to come, in State::Data
};

}  // namespace tokstress::net
