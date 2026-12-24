#include <cstdint>
#include <variant>

#include "orderbook/book/event_hasher.hpp"
#include "orderbook/book/events.hpp"

namespace orderbook::book {

void EventHasher::on_added(const OrderAdded& event) noexcept {
    add(static_cast<std::int64_t>(EventName::OrderAdded));
    const auto& [seq, id, side, price, open_qty, last] = event;
    add(seq.value());
    add(id.value());
    add(static_cast<std::int64_t>(side));
    add(price.value());
    add(open_qty.value());
    add(last);
}

void EventHasher::on_reduced(const OrderReduced& event) noexcept {
    add(static_cast<std::int64_t>(EventName::OrderReduced));
    const auto& [seq, id, side, price, open_qty, by, reason, last] = event;
    add(seq.value());
    add(id.value());
    add(static_cast<std::int64_t>(side));
    add(price.value());
    add(open_qty.value());
    add(by.value());
    add(static_cast<std::int64_t>(reason));
    add(last);
}

void EventHasher::on_removed(const OrderRemoved& event) noexcept {
    add(static_cast<std::int64_t>(EventName::OrderRemoved));
    const auto& [seq, id, side, price, open_qty, reason, last] = event;
    add(seq.value());
    add(id.value());
    add(static_cast<std::int64_t>(side));
    add(price.value());
    add(open_qty.value());
    add(static_cast<std::int64_t>(reason));
    add(last);
}

void EventHasher::on_rejected(const OrderRejected& event) noexcept {
    add(static_cast<std::int64_t>(EventName::OrderRejected));
    const auto& [seq, operation, id, reason, last] = event;
    add(seq.value());
    add(static_cast<std::int64_t>(operation));
    add(id.value());
    add(static_cast<std::int64_t>(reason.index()));
    std::visit([this](auto r) { add(static_cast<std::int64_t>(r)); }, reason);
    add(last);
}

void EventHasher::on_trade(const Trade& event) noexcept {
    add(static_cast<std::int64_t>(EventName::Trade));
    const auto& [seq, trade_id, maker_id, taker_id, price, qty, aggressor, last] = event;
    add(seq.value());
    add(trade_id.value());
    add(maker_id.value());
    add(taker_id.value());
    add(price.value());
    add(qty.value());
    add(static_cast<std::int64_t>(aggressor));
    add(last);
}

void EventHasher::on_accepted(const OrderAccepted& event) noexcept {
    add(static_cast<std::int64_t>(EventName::OrderAccepted));
    const auto& [seq, id, price, total_qty, arrival_time, side,
                 order_type, time_in_force, last, expire_date] = event;
    add(seq.value());
    add(id.value());
    add(price.has_value());
    if (price) add(price->value());
    add(total_qty.value());
    add(arrival_time.time_since_epoch().count());
    add(static_cast<std::int64_t>(side));
    add(static_cast<std::int64_t>(order_type));
    add(static_cast<std::int64_t>(time_in_force));
    add(last);

    add(static_cast<int>(expire_date.year()));
    add(static_cast<unsigned>(expire_date.month()));
    add(static_cast<unsigned>(expire_date.day()));
}

void EventHasher::on_ended(const OrderEnded& event) noexcept {
    add(static_cast<std::int64_t>(EventName::OrderEnded));
    const auto& [seq, id, unfilled_qty, reason, last] = event;
    add(seq.value());
    add(id.value());
    add(unfilled_qty.value());
    add(static_cast<std::int64_t>(reason));
    add(last);
}

void EventHasher::on_modified(const OrderModified& event) noexcept {
    add(static_cast<std::int64_t>(EventName::OrderModified));
    const auto& [seq, id, price, open_qty, arrival_time, side, order_type, last] = event;
    add(seq.value());
    add(id.value());
    add(price.has_value());
    if (price) add(price->value());
    add(open_qty.value());
    add(arrival_time.time_since_epoch().count());
    add(static_cast<std::int64_t>(side));
    add(static_cast<std::int64_t>(order_type));
    add(last);
}

void EventHasher::on_cleared(const BookCleared& event) noexcept {
    add(static_cast<std::int64_t>(EventName::BookCleared));
    const auto& [seq, last] = event;
    add(seq.value());
    add(last);
}

std::uint64_t EventHasher::value() const {
    return hasher_.value();
}

void EventHasher::add(std::int64_t value) {
    hasher_.add(static_cast<std::uint64_t>(value));
}

} // namespace orderbook::book
