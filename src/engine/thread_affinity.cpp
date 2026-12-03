#include "tokstress/engine/thread_affinity.hpp"

#ifdef __linux__
#include <pthread.h>
#include <sched.h>

#include <system_error>
#include <vector>
#endif

namespace tokstress::engine {

std::size_t select_cpu(std::span<const std::size_t> allowed, std::size_t index) {
    return allowed[index % allowed.size()];
}

#ifdef __linux__

// The CPU_* macros expand to code that trips these warnings in some libc versions.
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wold-style-cast"
#pragma GCC diagnostic ignored "-Wsign-conversion"
#pragma GCC diagnostic ignored "-Wconversion"

bool thread_pinning_supported() noexcept {
    return true;
}

std::optional<std::string> pin_current_thread(std::size_t index) {
    cpu_set_t set;
    CPU_ZERO(&set);
    if (int rc = pthread_getaffinity_np(pthread_self(), sizeof(set), &set); rc != 0) {
        return "pthread_getaffinity_np: " + std::generic_category().message(rc);
    }
    std::vector<std::size_t> allowed;
    for (std::size_t cpu = 0; cpu < CPU_SETSIZE; ++cpu) {
        if (CPU_ISSET(cpu, &set)) {
            allowed.push_back(cpu);
        }
    }
    if (allowed.empty()) {
        return "no CPU available to pin to";
    }
    CPU_ZERO(&set);
    CPU_SET(select_cpu(allowed, index), &set);
    if (int rc = pthread_setaffinity_np(pthread_self(), sizeof(set), &set); rc != 0) {
        return "pthread_setaffinity_np: " + std::generic_category().message(rc);
    }
    return std::nullopt;
}

#pragma GCC diagnostic pop

#else

bool thread_pinning_supported() noexcept {
    return false;
}

std::optional<std::string> pin_current_thread(std::size_t /*index*/) {
    return "thread pinning is only supported on Linux";
}

#endif

}  // namespace tokstress::engine
