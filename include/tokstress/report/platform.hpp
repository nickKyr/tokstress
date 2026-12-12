#pragma once

namespace tokstress::report {

/// The platform advice depends on. Anything other than macOS is treated like Linux.
enum class Platform { MacOs, Linux };

#ifdef __APPLE__
inline constexpr Platform kPlatform = Platform::MacOs;
#else
inline constexpr Platform kPlatform = Platform::Linux;
#endif

/// Whether to suggest --precise-timers for late open-loop sends: only on macOS, where a sleeping
/// thread wakes about 1 ms late, and only if it is not on already. Linux timers are already
/// punctual, so there it rarely helps, and its polling can cost a little under CPU contention.
[[nodiscard]] constexpr bool suggest_precise_timers(bool precise_timers, Platform platform) {
    return platform == Platform::MacOs && !precise_timers;
}

}  // namespace tokstress::report
