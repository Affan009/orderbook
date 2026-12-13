#pragma once

#include "orderbook/book/events.hpp"

namespace orderbook::book {

// Receives every event and rejection from an OrderBook. Added, removed and reduced events come
// after their change; accepted, modified and trade events come before the changes they lead to.
// A listener must not call a state-changing book function from inside these calls.
class OrderBookListener {
public:
    virtual ~OrderBookListener() = default;

    virtual void on_added(const OrderAdded&) noexcept {}
    virtual void on_reduced(const OrderReduced&) noexcept {}
    virtual void on_removed(const OrderRemoved&) noexcept {}
    virtual void on_rejected(const OrderRejected&) noexcept {}
    virtual void on_trade(const Trade&) noexcept {}
    virtual void on_accepted(const OrderAccepted&) noexcept {}
    virtual void on_ended(const OrderEnded&) noexcept {}
    virtual void on_modified(const OrderModified&) noexcept {}
    virtual void on_cleared(const BookCleared&) noexcept {}
};

// The default listener: ignores everything.
class NullListener final : public OrderBookListener {};

} // namespace orderbook::book
