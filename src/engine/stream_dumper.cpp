#include "tokstress/engine/stream_dumper.hpp"

#include <cstdio>
#include <fstream>

namespace tokstress::engine {

StreamDumper::StreamDumper(std::filesystem::path dir) : dir_(std::move(dir)) {
    std::filesystem::create_directories(dir_);
    thread_ = std::thread([this] { run(); });
}

StreamDumper::~StreamDumper() {
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        stop_ = true;
    }
    ready_.notify_one();
    thread_.join();
}

void StreamDumper::submit(std::uint64_t seq, std::string bytes) {
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        queue_.emplace_back(seq, std::move(bytes));
    }
    ready_.notify_one();
}

std::string StreamDumper::file_name(std::uint64_t seq) {
    std::string digits = std::to_string(seq);
    if (digits.size() < 6) {
        digits.insert(0, 6 - digits.size(), '0');
    }
    return digits + ".http";
}

void StreamDumper::run() {
    bool warned = false;
    while (true) {
        std::pair<std::uint64_t, std::string> item;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            ready_.wait(lock, [this] { return stop_ || !queue_.empty(); });
            if (queue_.empty()) {
                return;  // stopped, and everything is written
            }
            item = std::move(queue_.front());
            queue_.pop_front();
        }
        std::ofstream file(dir_ / file_name(item.first), std::ios::binary);
        file.write(item.second.data(), static_cast<std::streamsize>(item.second.size()));
        if (!file && !warned) {
            warned = true;
            std::fprintf(stderr, "tokstress: warning: --dump-stream: cannot write to %s\n",
                         dir_.string().c_str());
        }
    }
}

}  // namespace tokstress::engine
