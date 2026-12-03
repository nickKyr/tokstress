#pragma once

#include <asio.hpp>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <vector>

#include "tokstress/net/http_request.hpp"
#include "tokstress/time.hpp"

namespace tokstress::net {

/// The server's addresses, resolved once at startup and shared by all workers, so that DNS is never
/// part of a measured request. After `kFailuresBeforeRefresh` connect failures in a row it resolves
/// again in the background (the server may have moved); connects never wait for that. Only touched
/// when connecting, hence the plain mutex (docs/design.md 2.5). Must be owned by a `shared_ptr`.
class AddressBook : public std::enable_shared_from_this<AddressBook> {
public:
    using Addresses = std::vector<asio::ip::tcp::endpoint>;
    /// Blocking lookup; empty on failure. The default uses the system resolver.
    using Lookup = std::function<Addresses(const Endpoint&)>;

    static constexpr unsigned kFailuresBeforeRefresh = 3;
    static constexpr Duration kMinRefreshInterval = std::chrono::seconds(1);

    /// An IP literal with a numeric port is ready at once and never looked up.
    explicit AddressBook(Endpoint endpoint, Lookup lookup = system_lookup,
                         Duration min_refresh_interval = kMinRefreshInterval);

    /// Resolves unless already done. False if that failed or took longer than `timeout` (0 == no
    /// limit); an overdue lookup is abandoned, since system lookups cannot be cancelled.
    [[nodiscard]] bool resolve(Duration timeout);

    /// Empty before a successful `resolve()`.
    [[nodiscard]] Addresses addresses() const;

    void on_connected();
    /// May start a background lookup; a failed one keeps the old addresses.
    void on_connect_failed();

    /// Lookups started so far.
    [[nodiscard]] std::uint64_t lookups() const;

    [[nodiscard]] static Addresses system_lookup(const Endpoint& endpoint);

private:
    void start_lookup();  ///< with `mutex_` held

    Endpoint endpoint_;
    Lookup lookup_;
    Duration min_refresh_interval_;
    bool literal_ = false;
    mutable std::mutex mutex_;
    std::condition_variable lookup_done_;
    Addresses addresses_;
    bool looking_up_ = false;
    unsigned failures_ = 0;  ///< connect failures in a row
    std::uint64_t lookups_ = 0;
    TimePoint last_lookup_{};
};

}  // namespace tokstress::net
