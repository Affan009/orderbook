#pragma once

#include "orderbook/book/events.hpp"
#include "orderbook/book/listener.hpp"
#include "orderbook/core/fnv1a.hpp"

namespace orderbook::book {

// Goes into the hash before an event's fields and says which event it is. The order must not
// change; a new event goes at the end.
enum class EventName : std::uint8_t {
    OrderAdded, OrderReduced, OrderRemoved,
    OrderRejected, Trade, OrderAccepted,
    OrderEnded, OrderModified, BookCleared
};

// A listener that rolls every event into one number: equal numbers mean two runs almost surely
// sent the same events in the same order. It keeps no events and does not pass them on.
class EventHasher final : public OrderBookListener {
public:
    void on_added(const OrderAdded& event) noexcept override;
    void on_reduced(const OrderReduced& event) noexcept override;
    void on_removed(const OrderRemoved& event) noexcept override;
    void on_rejected(const OrderRejected&) noexcept override;
    void on_trade(const Trade& event) noexcept override;
    void on_accepted(const OrderAccepted&) noexcept override;
    void on_ended(const OrderEnded& event) noexcept override;
    void on_modified(const OrderModified&) noexcept override;
    void on_cleared(const BookCleared& event) noexcept override;
    std::uint64_t value() const;

private:
    void add(std::int64_t value);

    core::Fnv1a hasher_;
};

} // namespace orderbook::book
