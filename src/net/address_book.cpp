#include "tokstress/net/address_book.hpp"

#include <charconv>
#include <exception>
#include <thread>

namespace tokstress::net {

AddressBook::AddressBook(Endpoint endpoint, Lookup lookup, Duration min_refresh_interval)
    : endpoint_(std::move(endpoint)),
      lookup_(std::move(lookup)),
      min_refresh_interval_(min_refresh_interval) {
    asio::error_code ec;
    const auto address = asio::ip::make_address(endpoint_.host, ec);
    std::uint16_t port = 0;
    const char* const end = endpoint_.port.data() + endpoint_.port.size();
    const auto parsed = std::from_chars(endpoint_.port.data(), end, port);
    if (!ec && parsed.ec == std::errc{} && parsed.ptr == end) {
        literal_ = true;
        addresses_.emplace_back(address, port);
    }
}

AddressBook::Addresses AddressBook::system_lookup(const Endpoint& endpoint) {
    asio::io_context io;
    asio::ip::tcp::resolver resolver(io);
    asio::error_code ec;
    Addresses found;
    for (const auto& entry : resolver.resolve(endpoint.host, endpoint.port, ec)) {
        found.push_back(entry.endpoint());
    }
    return found;
}

void AddressBook::start_lookup() {
    looking_up_ = true;
    ++lookups_;
    last_lookup_ = tokstress::now();
    // Detached: it cannot be cancelled, and nothing should have to wait for it.
    std::thread([self = shared_from_this()] {
        Addresses found;
        try {
            found = self->lookup_(self->endpoint_);
        } catch (const std::exception&) {
            found.clear();
        }
        const std::scoped_lock lock(self->mutex_);
        if (!found.empty()) {
            self->addresses_ = std::move(found);
        }
        self->looking_up_ = false;
        self->lookup_done_.notify_all();
    }).detach();
}

bool AddressBook::resolve(Duration timeout) {
    std::unique_lock lock(mutex_);
    if (addresses_.empty()) {
        if (!looking_up_) {
            start_lookup();
        }
        lookup_done_.wait_until(lock, deadline_after(tokstress::now(), timeout),
                                [this] { return !looking_up_; });
    }
    return !addresses_.empty();
}

AddressBook::Addresses AddressBook::addresses() const {
    const std::scoped_lock lock(mutex_);
    return addresses_;
}

void AddressBook::on_connected() {
    const std::scoped_lock lock(mutex_);
    failures_ = 0;
}

void AddressBook::on_connect_failed() {
    const std::scoped_lock lock(mutex_);
    if (literal_ || ++failures_ < kFailuresBeforeRefresh || looking_up_ ||
        tokstress::now() - last_lookup_ < min_refresh_interval_) {
        return;
    }
    failures_ = 0;
    start_lookup();
}

std::uint64_t AddressBook::lookups() const {
    const std::scoped_lock lock(mutex_);
    return lookups_;
}

}  // namespace tokstress::net
