#pragma once

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

namespace tokstress::engine {

/// `--dump-stream DIR`: writes the raw response bytes of each request to `DIR/<seq>.http` on its
/// own thread, so that file I/O never runs on a worker's event loop. Shared by
/// all workers.
class StreamDumper {
public:
    /// Creates `dir` if needed; throws `std::filesystem::filesystem_error` if it cannot.
    explicit StreamDumper(std::filesystem::path dir);
    /// Writes everything submitted so far, then stops.
    ~StreamDumper();

    StreamDumper(const StreamDumper&) = delete;
    StreamDumper& operator=(const StreamDumper&) = delete;
    StreamDumper(StreamDumper&&) = delete;
    StreamDumper& operator=(StreamDumper&&) = delete;

    /// Queues `bytes` for `DIR/<seq>.http`; never blocks on I/O.
    void submit(std::uint64_t seq, std::string bytes);

    /// `seq` as a file name, zero-padded so that a directory listing is in request order.
    [[nodiscard]] static std::string file_name(std::uint64_t seq);

private:
    void run();

    std::filesystem::path dir_;
    std::mutex mutex_;
    std::condition_variable ready_;
    std::deque<std::pair<std::uint64_t, std::string>> queue_;
    bool stop_ = false;
    std::thread thread_;
};

}  // namespace tokstress::engine
