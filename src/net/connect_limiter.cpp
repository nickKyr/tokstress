#include "tokstress/net/connect_limiter.hpp"

namespace tokstress::net {

asio::awaitable<ConnectLimiter::Turn> ConnectLimiter::acquire(TimePoint deadline) {
    if (in_use_ < limit_) {  // never the case while anyone waits: release() serves waiters first
        ++in_use_;
        co_return Turn{true, Duration::zero()};
    }
    const TimePoint start = tokstress::now();
    auto waiter = std::make_shared<Waiter>(Waiter{asio::steady_timer(executor_, deadline)});
    waiters_.push_back(waiter);
    co_await waiter->timer.async_wait(asio::as_tuple(asio::use_awaitable));
    if (!waiter->granted) {
        std::erase(waiters_, waiter);
    }
    co_return Turn{waiter->granted, tokstress::now() - start};
}

void ConnectLimiter::release() {
    if (waiters_.empty()) {
        --in_use_;
        return;
    }
    const auto waiter = std::move(waiters_.front());
    waiters_.pop_front();
    waiter->granted = true;
    waiter->timer.cancel();
}

}  // namespace tokstress::net
