#pragma once

#include <string_view>

namespace tokstress::report {

/// The platform advice depends on. Anything other than macOS is treated like Linux.
enum class Platform { MacOs, Linux };

#ifdef __APPLE__
inline constexpr Platform kPlatform = Platform::MacOs;
#else
inline constexpr Platform kPlatform = Platform::Linux;
#endif

/// Where tokstress runs, for summary.json and the HTML report: "<system> <architecture>".
inline constexpr std::string_view kPlatformName =
// Matches the #elif defined(...) branches below.
// NOLINTNEXTLINE(readability-use-concise-preprocessor-directives)
#if defined(__APPLE__)
    "macOS"
#elif defined(__linux__)
    "Linux"
#elif defined(_WIN32)
    "Windows"
#else
    "unknown"
#endif
#if defined(__aarch64__) || defined(_M_ARM64)
    " arm64";
#elif defined(__x86_64__) || defined(_M_X64)
    " x86_64";
#else
    " other";
#endif

/// Whether to suggest --precise-timers for late open-loop sends: only on macOS, where a sleeping
/// thread wakes about 1 ms late, and only if it is not on already. Linux timers are already
/// punctual, so there it rarely helps, and its polling can cost a little under CPU contention.
[[nodiscard]] constexpr bool suggest_precise_timers(bool precise_timers, Platform platform) {
    return platform == Platform::MacOs && !precise_timers;
}

}  // namespace tokstress::report
