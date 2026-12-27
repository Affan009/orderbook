#include <algorithm>
#include <cassert>
#include <limits>
#include <optional>
#include <ostream>
#include <span>
#include <stdexcept>
#include <type_traits>
#include <vector>

#include "orderbook/book/order_book.hpp"

namespace orderbook::book {

namespace {

// Shared by every book built without a listener; it has no state, so sharing is safe.
NullListener null_listener;

OrderRow to_row(const Order& order) {
    return OrderRow{.id = order.id, .owner = order.owner,
                    .time_in_force = order.time_in_force,
                    .expire_date = order.expire_date,
                    .self_match_group = order.self_match_group,
                    .price = order.price, .open_qty = order.open_qty,
                    .executed_qty = order.executed_qty,
                    .arrival_time = order.arrival_time};
}

} // namespace

OrderBook::OrderBook() : listener_{&null_listener} {}

OrderBook::OrderBook(OrderBookListener& listener, BookConfig config)
    : listener_{&listener}, config_{config} {
    if (config_.protection_band.has_value() && config_.protection_band->value() < 0) {
        throw std::invalid_argument{"protection band must not be negative"};
    }
}

SubmitResult OrderBook::submit_order(const OrderRequest& request) {
    assert(!in_callback_ && "Listener must not call back into the order book");

    if (request.id == core::no_order_id) {
        return reject(Operation::Submit, request.id, SubmitResult::InvalidOrderId);
    }
    if (request.owner == core::no_owner) {
        return reject(Operation::Submit, request.id, SubmitResult::InvalidOwnerId);
    }
    if (request.side == core::Side::None) {
        return reject(Operation::Submit, request.id, SubmitResult::InvalidSide);
    }
    if (request.total_qty == core::Qty{0}) {
        return reject(Operation::Submit, request.id, SubmitResult::ZeroQuantity);
    }
    if (request.total_qty > max_order_qty) {
        return reject(Operation::Submit, request.id, SubmitResult::QuantityTooLarge);
    }
    if (orders_by_id_.contains(request.id)) {
        return reject(Operation::Submit, request.id, SubmitResult::DuplicateOrderId);
    }
    // The type and the price must agree: a forgotten price must never turn a limit order into a
    // market sweep.
    if (request.order_type == OrderType::Limit && !request.price.has_value()) {
        return reject(Operation::Submit, request.id, SubmitResult::MissingPrice);
    }
    if (request.order_type == OrderType::Market && request.price.has_value()) {
        return reject(Operation::Submit, request.id, SubmitResult::MarketWithPrice);
    }
    if (request.time_in_force == TimeInForce::GTD && request.expire_date == core::no_market_date) {
        return reject(Operation::Submit, request.id, SubmitResult::MissingExpireDate);
    }
    if (request.time_in_force != TimeInForce::GTD && request.expire_date != core::no_market_date) {
        return reject(Operation::Submit, request.id, SubmitResult::DateWithoutGtd);
    }
    if (request.time_in_force == TimeInForce::GTD && !request.expire_date.ok()) {
        return reject(Operation::Submit, request.id, SubmitResult::InvalidExpireDate);
    }

    send(OrderAccepted{.seq = core::SeqNum{next_seq_++}, .id = request.id,
                       .price = request.price, .total_qty = request.total_qty,
                       .arrival_time = request.arrival_time, .side = request.side,
                       .order_type = request.order_type, .time_in_force = request.time_in_force,
                       .last = false, .expire_date = request.expire_date});

    // Worked out once, on arrival: a market order's limit comes from the protection band, and
    // stays empty with no band; a limit order's limit is its own price.
    const std::optional<core::Price> limit = (request.order_type == OrderType::Market) ?
                                              protection_limit(request.side) : request.price;
    const std::optional<SelfMatchMode> mode = self_match_mode(request.self_match);

    // A FOK trades in full or not at all: if the book cannot fill it, nothing trades.
    if (request.time_in_force == TimeInForce::FOK) {
        if (!can_fill(request.side, limit, request.total_qty,
                      request.owner, request.self_match_group, mode)) {
            send(OrderEnded{.seq = core::SeqNum{next_seq_++}, .id = request.id,
                            .unfilled_qty = request.total_qty,
                            .reason = EndReason::InsufficientQty,
                            .last = true});
            return SubmitResult::Cancelled;
        }
    }

    // Matching stops at `limit`; a market order without a protection band has none and sweeps.
    const MatchOutcome outcome = match_orders(
        request.id, request.side, limit, request.total_qty,
        request.owner, request.self_match_group, mode
    );

    if (outcome.self_match_stop) {
        send(OrderEnded{.seq = core::SeqNum{next_seq_++}, .id = request.id,
                        .unfilled_qty = outcome.remaining_qty, .reason = EndReason::SelfMatch,
                        .last = true});
        assert(!is_crossed() && "Book must be uncrossed");
        return SubmitResult::Cancelled;
    }

    if (outcome.remaining_qty > core::Qty{0}) {
        // An IOC or a market order never rests: what is left is cancelled.
        if (request.time_in_force == TimeInForce::IOC || request.order_type == OrderType::Market) {
            const std::optional<core::Price> best_opposite =
                (request.side == core::Side::Buy) ? best_ask() : best_bid();
            const bool stopped_at_limit =
                request.order_type == OrderType::Market && best_opposite.has_value();
            const EndReason reason =
                stopped_at_limit ? EndReason::ProtectionLimit : EndReason::NoLiquidity;
            send(OrderEnded{.seq = core::SeqNum{next_seq_++}, .id = request.id,
                            .unfilled_qty = outcome.remaining_qty, .reason = reason,
                            .last = true});
            assert(!is_crossed() && "Book must be uncrossed");
            return SubmitResult::Cancelled;
        }

        // Whatever is left rests at the taker's own price. Executed is what traded just now. It is
        // counted, not worked out from the total: a self-match Decrement lowers what is left
        // without a trade.
        assert(request.price.has_value() && "A resting limit order has a price");
        insert_resting(Order{.id = request.id, .owner = request.owner,
                             .side = request.side,
                             .time_in_force = request.time_in_force,
                             .expire_date = request.expire_date,
                             .self_match_group = request.self_match_group,
                             .price = *request.price, .open_qty = outcome.remaining_qty,
                             .executed_qty = outcome.traded_qty,
                             .arrival_time = request.arrival_time});
        send(OrderAdded{.seq = core::SeqNum{next_seq_++}, .id = request.id,
                        .side = request.side, .price = *request.price,
                        .open_qty = outcome.remaining_qty, .last = true});

        assert(!is_crossed() && "Book must be uncrossed");
        return (outcome.traded_qty == core::Qty{0}) ?
                SubmitResult::Rested : SubmitResult::PartiallyFilled;
    }

    send(OrderEnded{.seq = core::SeqNum{next_seq_++}, .id = request.id,
                    .unfilled_qty = outcome.remaining_qty, .reason = EndReason::Filled,
                    .last = true});
    assert(!is_crossed() && "Book must be uncrossed");
    return SubmitResult::Filled;
}

CancelResult OrderBook::cancel_order(const CancelRequest& request) {
    assert(!in_callback_ && "Listener must not call back into the order book");

    if (request.owner == core::no_owner) {
        return reject(Operation::Cancel, request.id, CancelResult::InvalidOwnerId);
    }

    // Another firm's order is answered as if it were not there: a firm learns nothing about
    // other firms' orders.
    const auto map_it = orders_by_id_.find(request.id);
    if (map_it == orders_by_id_.end() || request.owner != map_it->second->owner) {
        return reject(Operation::Cancel, request.id, CancelResult::UnknownOrderId);
    }

    const Order removed = remove_resting(map_it->second);
    send(OrderRemoved{.seq = core::SeqNum{next_seq_++}, .id = removed.id, .side = removed.side,
                      .price = removed.price, .open_qty = removed.open_qty,
                      .reason = RemoveReason::Cancelled, .last = true});
    return CancelResult::Cancelled;
}

ModifyResult OrderBook::modify_order(const ModifyRequest& request) {
    assert(!in_callback_ && "Listener must not call back into the order book");

    if (request.owner == core::no_owner) {
        return reject(Operation::Modify, request.id, ModifyResult::InvalidOwnerId);
    }

    // As in cancel_order: another firm's order looks like no order.
    const auto map_it = orders_by_id_.find(request.id);
    if (map_it == orders_by_id_.end() || request.owner != map_it->second->owner) {
        return reject(Operation::Modify, request.id, ModifyResult::UnknownOrderId);
    }
    if (request.total_qty == core::Qty{0}) {
        return reject(Operation::Modify, request.id, ModifyResult::ZeroQuantity);
    }
    if (request.total_qty > max_order_qty) {
        return reject(Operation::Modify, request.id, ModifyResult::QuantityTooLarge);
    }

    // The type and the price must agree: a forgotten price must never turn a limit order into a
    // market sweep.
    if (request.order_type == OrderType::Limit && !request.price.has_value()) {
        return reject(Operation::Modify, request.id, ModifyResult::MissingPrice);
    }
    if (request.order_type == OrderType::Market && request.price.has_value()) {
        return reject(Operation::Modify, request.id, ModifyResult::MarketWithPrice);
    }

    const auto order_it = map_it->second;
    const core::OwnerId order_owner = order_it->owner;
    const core::Side order_side = order_it->side;
    const TimeInForce order_time_in_force = order_it->time_in_force;
    const core::MarketDate order_expire_date = order_it->expire_date;
    const SelfMatchGroup order_self_match_group = order_it->self_match_group;
    const core::Qty old_open_qty = order_it->open_qty;
    const core::Qty executed_qty = order_it->executed_qty;

    // A market modify has no price, and no price never equals the resting price, so it always
    // loses priority.
    const bool same_price = (request.price == order_it->price);
    // The request gives the order's new total; what already traded counts against it.
    const core::Qty new_open_qty = (request.total_qty <= executed_qty) ?
                                    core::Qty{0} : request.total_qty - executed_qty;

    const bool unchanged = (same_price && new_open_qty == old_open_qty);

    // Every accepted modify opens with OrderModified; when nothing changes it is also the last.
    send(OrderModified{.seq = core::SeqNum{next_seq_++}, .id = request.id,
                       .price = request.price, .open_qty = new_open_qty,
                       .arrival_time = request.arrival_time, .side = order_side,
                       .order_type = request.order_type, .last = unchanged});

    if (unchanged) return ModifyResult::Unchanged;

    // All the trader wanted has already traded: the rest is cancelled.
    if (new_open_qty == core::Qty{0}) {
        const Order removed = remove_resting(order_it);
        send(OrderRemoved{.seq = core::SeqNum{next_seq_++}, .id = removed.id,
                          .side = removed.side, .price = removed.price,
                          .open_qty = removed.open_qty,
                          .reason = RemoveReason::Modified, .last = true});
        return ModifyResult::Cancelled;
    }

    // Same price and smaller: the order keeps its priority.
    if (same_price && new_open_qty < old_open_qty) {
        const core::Qty by = old_open_qty - new_open_qty;
        const Order reduced = reduce_resting(order_it, by);
        send(OrderReduced{.seq = core::SeqNum{next_seq_++}, .id = reduced.id,
                          .side = reduced.side, .price = reduced.price,
                          .open_qty = reduced.open_qty,
                          .by = by,
                          .reason = ReduceReason::Modified, .last = true});
        return ModifyResult::KeptPriority;
    }

    // A new price or a larger quantity loses priority: the order leaves, then meets the book
    // as a taker.
    const Order removed = remove_resting(order_it);
    send(OrderRemoved{.seq = core::SeqNum{next_seq_++}, .id = removed.id,
                      .side = removed.side, .price = removed.price,
                      .open_qty = removed.open_qty,
                      .reason = RemoveReason::Modified, .last = false});

    // Worked out once, on arrival: a market order's limit comes from the protection band, and
    // stays empty with no band; a limit order's limit is its own price.
    const std::optional<core::Price> limit = (request.order_type == OrderType::Market) ?
                                              protection_limit(order_side) : request.price;
    const std::optional<SelfMatchMode> mode = self_match_mode(request.self_match);

    // Only what is open meets the book, so that is the taker's whole quantity.
    const MatchOutcome outcome = match_orders(
        request.id, order_side, limit, new_open_qty,
        order_owner, order_self_match_group, mode
    );

    if (outcome.self_match_stop) {
        send(OrderEnded{.seq = core::SeqNum{next_seq_++}, .id = request.id,
                        .unfilled_qty = outcome.remaining_qty, .reason = EndReason::SelfMatch,
                        .last = true});
        assert(!is_crossed() && "Book must be uncrossed");

        return ModifyResult::Cancelled;
    }

    // A market order never rests: what is left is cancelled. A limit order's rest goes to the
    // new price, behind the orders already there.
    if (outcome.remaining_qty > core::Qty{0}) {
        if (request.order_type == OrderType::Market) {
            const std::optional<core::Price> best_opposite =
                (order_side == core::Side::Buy) ? best_ask() : best_bid();
            const bool stopped_at_limit = best_opposite.has_value();
            const EndReason reason =
                stopped_at_limit ? EndReason::ProtectionLimit : EndReason::NoLiquidity;
            send(OrderEnded{.seq = core::SeqNum{next_seq_++}, .id = request.id,
                            .unfilled_qty = outcome.remaining_qty, .reason = reason,
                            .last = true});
            assert(!is_crossed() && "Book must be uncrossed");

            return ModifyResult::Cancelled;
        }

        // Executed is the old count plus what traded just now. It is counted, not worked out from
        // the total: a self-match Decrement lowers what is left without a trade.
        assert(request.price.has_value() && "A resting limit order has a price");
        insert_resting(Order{.id = request.id, .owner = order_owner,
                             .side = order_side,
                             .time_in_force = order_time_in_force,
                             .expire_date = order_expire_date,
                             .self_match_group = order_self_match_group,
                             .price = *request.price, .open_qty = outcome.remaining_qty,
                             .executed_qty = executed_qty + outcome.traded_qty,
                             .arrival_time = request.arrival_time});
        send(OrderAdded{.seq = core::SeqNum{next_seq_++}, .id = request.id,
                        .side = order_side, .price = *request.price,
                        .open_qty = outcome.remaining_qty, .last = true});

        assert(!is_crossed() && "Book must be uncrossed");
        return (outcome.traded_qty == core::Qty{0}) ?
                ModifyResult::LostPriority : ModifyResult::PartiallyFilled;
    }

    send(OrderEnded{.seq = core::SeqNum{next_seq_++}, .id = request.id,
                    .unfilled_qty = outcome.remaining_qty, .reason = EndReason::Filled,
                    .last = true});
    assert(!is_crossed() && "Book must be uncrossed");

    return ModifyResult::Filled;
}

std::size_t OrderBook::expire_orders(core::MarketDate next_trading_date) {
    assert(!in_callback_ && "Listener must not call back into the order book");
    assert(next_trading_date.ok() && "The next trading date must be a real date");

    // Pass 1 only collects ids: removing while walking could erase the level being walked.
    // Pass 2 removes them in that (book) order; only the final event is marked last.
    std::vector<core::OrderId> orders_to_expire;

    for (const auto& [price, level] : bids_) {
        for (const Order& order : level) {
            if (order.time_in_force == TimeInForce::GFD ||
                (order.time_in_force == TimeInForce::GTD &&
                 order.expire_date < next_trading_date)) {
                orders_to_expire.push_back(order.id);
            }
        }
    }

    for (const auto& [price, level] : asks_) {
        for (const Order& order : level) {
            if (order.time_in_force == TimeInForce::GFD ||
                (order.time_in_force == TimeInForce::GTD &&
                 order.expire_date < next_trading_date)) {
                orders_to_expire.push_back(order.id);
            }
        }
    }

    const std::size_t expired_count = orders_to_expire.size();
    for (std::size_t i = 0; i < expired_count; ++i) {
        const auto map_it = orders_by_id_.find(orders_to_expire[i]);
        const Order removed = remove_resting(map_it->second);
        send(OrderRemoved{.seq = core::SeqNum{next_seq_++}, .id = removed.id,
                          .side = removed.side, .price = removed.price,
                          .open_qty = removed.open_qty,
                          .reason = RemoveReason::Expired,
                          .last = (i + 1 == expired_count)});
    }

    return expired_count;
}

ApplyAddResult OrderBook::apply_add(
    core::OrderId id,
    core::Side side,
    core::Price price,
    core::Qty open_qty,
    core::Timestamp arrival_time
) {
    assert(!in_callback_ && "Listener must not call back into the order book");

    if (id == core::no_order_id) {
        return reject(Operation::ApplyAdd, id, ApplyAddResult::InvalidOrderId);
    }
    if (side == core::Side::None) {
        return reject(Operation::ApplyAdd, id, ApplyAddResult::InvalidSide);
    }
    if (open_qty == core::Qty{0}) {
        return reject(Operation::ApplyAdd, id, ApplyAddResult::ZeroQuantity);
    }
    if (open_qty > max_order_qty) {
        return reject(Operation::ApplyAdd, id, ApplyAddResult::QuantityTooLarge);
    }
    if (orders_by_id_.contains(id)) {
        return reject(Operation::ApplyAdd, id, ApplyAddResult::DuplicateOrderId);
    }

    insert_resting(Order{.id = id, .side = side, .time_in_force = TimeInForce::GTC,
                         .expire_date = core::no_market_date, .price = price,
                         .open_qty = open_qty, .executed_qty = core::Qty{0},
                         .arrival_time = arrival_time});
    send(OrderAdded{.seq = core::SeqNum{next_seq_++}, .id = id, .side = side, .price = price,
                    .open_qty = open_qty, .last = true});

    return ApplyAddResult::Accepted;
}

// Same change as cancel_order, but for a feed's report.
ApplyCancelResult OrderBook::apply_cancel(core::OrderId id) {
    assert(!in_callback_ && "Listener must not call back into the order book");

    const auto map_it = orders_by_id_.find(id);
    if (map_it == orders_by_id_.end()) {
        return reject(Operation::ApplyCancel, id, ApplyCancelResult::UnknownOrderId);
    }

    const Order removed = remove_resting(map_it->second);
    send(OrderRemoved{.seq = core::SeqNum{next_seq_++}, .id = removed.id, .side = removed.side,
                      .price = removed.price, .open_qty = removed.open_qty,
                      .reason = RemoveReason::Cancelled, .last = true});
    return ApplyCancelResult::Cancelled;
}

ApplyModifyResult OrderBook::apply_modify(
    core::OrderId id,
    core::Price new_price,
    core::Qty new_open_qty,
    core::Timestamp time
) {
    assert(!in_callback_ && "Listener must not call back into the order book");

    const auto map_it = orders_by_id_.find(id);
    if (map_it == orders_by_id_.end()) {
        return reject(Operation::ApplyModify, id, ApplyModifyResult::UnknownOrderId);
    }
    if (new_open_qty == core::Qty{0}) {
        return reject(Operation::ApplyModify, id, ApplyModifyResult::ZeroQuantity);
    }
    if (new_open_qty > max_order_qty) {
        return reject(Operation::ApplyModify, id, ApplyModifyResult::QuantityTooLarge);
    }

    const auto order_it = map_it->second;

    const core::Side side = order_it->side;
    const core::Price price = order_it->price;
    const core::Qty old_open_qty = order_it->open_qty;

    if (new_price == price && new_open_qty <= old_open_qty) {
        // Same price and not larger: the order keeps its place in the queue.
        if (new_open_qty < old_open_qty) {
            const core::Qty by = old_open_qty - new_open_qty;
            const Order reduced = reduce_resting(order_it, by);
            send(OrderReduced{.seq = core::SeqNum{next_seq_++}, .id = reduced.id,
                              .side = reduced.side, .price = reduced.price,
                              .open_qty = reduced.open_qty, .by = by,
                              .reason = ReduceReason::Modified, .last = true});
        }
        // (new_open_qty == old_open_qty changes nothing, so nothing is sent.)
    } else {
        // Larger, or a new price: it loses its place, so it leaves and re-enters at the back.
        const Order removed = remove_resting(order_it);
        send(OrderRemoved{.seq = core::SeqNum{next_seq_++}, .id = removed.id, .side = removed.side,
                          .price = removed.price, .open_qty = removed.open_qty,
                          .reason = RemoveReason::Modified, .last = false});

        insert_resting(Order{.id = id, .owner = removed.owner, .side = side,
                             .time_in_force = TimeInForce::GTC, .expire_date = core::no_market_date,
                             .self_match_group = removed.self_match_group,
                             .price = new_price, .open_qty = new_open_qty,
                             .executed_qty = removed.executed_qty, .arrival_time = time});
        send(OrderAdded{.seq = core::SeqNum{next_seq_++}, .id = id, .side = side,
                        .price = new_price, .open_qty = new_open_qty, .last = true});
    }

    return ApplyModifyResult::Modified;
}

ApplyReduceResult OrderBook::apply_reduce(core::OrderId id, core::Qty by) {
    assert(!in_callback_ && "Listener must not call back into the order book");

    const auto map_it = orders_by_id_.find(id);
    if (map_it == orders_by_id_.end()) {
        return reject(Operation::ApplyReduce, id, ApplyReduceResult::UnknownOrderId);
    }
    if (by == core::Qty{0}) {
        return reject(Operation::ApplyReduce, id, ApplyReduceResult::ZeroQuantity);
    }

    const auto order_it = map_it->second;

    // Taking at least what remains removes the order (the feed's "partial cancel" can take it all).
    if (by >= order_it->open_qty) {
        const Order removed = remove_resting(order_it);
        send(OrderRemoved{.seq = core::SeqNum{next_seq_++}, .id = removed.id, .side = removed.side,
                          .price = removed.price, .open_qty = removed.open_qty,
                          .reason = RemoveReason::Reduced, .last = true});
        return (by > removed.open_qty) ?
                ApplyReduceResult::OverReduced : ApplyReduceResult::Removed;
    }

    const Order reduced = reduce_resting(order_it, by);
    send(OrderReduced{.seq = core::SeqNum{next_seq_++}, .id = reduced.id, .side = reduced.side,
                      .price = reduced.price, .open_qty = reduced.open_qty, .by = by,
                      .reason = ReduceReason::Reduced, .last = true});
    return ApplyReduceResult::Reduced;
}

ApplyReplaceResult OrderBook::apply_replace(
    core::OrderId old_id,
    core::OrderId new_id,
    core::Price new_price,
    core::Qty new_open_qty,
    core::Timestamp time
) {
    assert(!in_callback_ && "Listener must not call back into the order book");

    if (new_id == core::no_order_id) {
        return reject(Operation::ApplyReplace, old_id, ApplyReplaceResult::InvalidOrderId);
    }
    const auto map_it = orders_by_id_.find(old_id);
    if (map_it == orders_by_id_.end()) {
        return reject(Operation::ApplyReplace, old_id, ApplyReplaceResult::UnknownOrderId);
    }
    if (new_open_qty == core::Qty{0}) {
        return reject(Operation::ApplyReplace, old_id, ApplyReplaceResult::ZeroQuantity);
    }
    if (new_open_qty > max_order_qty) {
        return reject(Operation::ApplyReplace, old_id, ApplyReplaceResult::QuantityTooLarge);
    }
    if (new_id != old_id && orders_by_id_.contains(new_id)) {
        return reject(Operation::ApplyReplace, old_id, ApplyReplaceResult::DuplicateOrderId);
    }

    const auto order_it = map_it->second;

    // Remove before insert: when new_id == old_id, the old index entry must be gone first.
    const Order removed = remove_resting(order_it);
    send(OrderRemoved{.seq = core::SeqNum{next_seq_++}, .id = removed.id, .side = removed.side,
                      .price = removed.price, .open_qty = removed.open_qty,
                      .reason = RemoveReason::Replaced, .last = false});

    insert_resting(Order{.id = new_id, .owner = removed.owner, .side = removed.side,
                         .time_in_force = TimeInForce::GTC, .expire_date = core::no_market_date,
                         .self_match_group = removed.self_match_group,
                         .price = new_price, .open_qty = new_open_qty,
                         .executed_qty = core::Qty{0}, .arrival_time = time});
    send(OrderAdded{.seq = core::SeqNum{next_seq_++}, .id = new_id, .side = removed.side,
                    .price = new_price, .open_qty = new_open_qty, .last = true});

    return ApplyReplaceResult::Replaced;
}

ApplyExecuteResult OrderBook::apply_execute(
    core::OrderId id,
    core::Qty fill_qty,
    core::TradeId trade_id,
    std::optional<core::Price> price,
    bool printable
) {
    assert(!in_callback_ && "Listener must not call back into the order book");

    const auto map_it = orders_by_id_.find(id);
    if (map_it == orders_by_id_.end()) {
        return reject(Operation::ApplyExecute, id, ApplyExecuteResult::UnknownOrderId);
    }
    if (fill_qty == core::Qty{0}) {
        return reject(Operation::ApplyExecute, id, ApplyExecuteResult::ZeroQuantity);
    }

    const auto order_it = map_it->second;
    // The aggressor took the resting order, so it was on the other side.
    const core::Side aggressor = (order_it->side == core::Side::Buy) ?
                                  core::Side::Sell : core::Side::Buy;

    // The feed reports at most what rests; more means the feed overstated.
    const core::Qty filled_qty = std::min(fill_qty, order_it->open_qty);
    const bool overfilled = fill_qty > order_it->open_qty;

    // Non-printable shares come later in one auction print, so no trade is sent.
    if (printable) {
        send(Trade{.seq = core::SeqNum{next_seq_++}, .trade_id = trade_id,
                   .maker_id = order_it->id, .taker_id = core::no_order_id,
                   .price = price.value_or(order_it->price), .qty = filled_qty,
                   .aggressor = aggressor, .last = false});
    }

    if (filled_qty == order_it->open_qty) {
        const Order removed = remove_resting(order_it);
        send(OrderRemoved{.seq = core::SeqNum{next_seq_++}, .id = removed.id, .side = removed.side,
                          .price = removed.price, .open_qty = removed.open_qty,
                          .reason = RemoveReason::Filled, .last = true});
        return overfilled ? ApplyExecuteResult::Overfilled : ApplyExecuteResult::Filled;
    }

    const Order reduced = partial_fill_resting(order_it, filled_qty);
    send(OrderReduced{.seq = core::SeqNum{next_seq_++}, .id = reduced.id, .side = reduced.side,
                      .price = reduced.price, .open_qty = reduced.open_qty, .by = filled_qty,
                      .reason = ReduceReason::Filled, .last = true});
    return ApplyExecuteResult::PartiallyFilled;
}

std::size_t OrderBook::apply_clear() {
    assert(!in_callback_ && "Listener must not call back into the order book");

    const std::size_t cleared_count = orders_by_id_.size();
    orders_by_id_.clear();
    bids_.clear();
    asks_.clear();
    send(BookCleared{.seq = core::SeqNum{next_seq_++}, .last = true});
    return cleared_count;
}

bool OrderBook::is_crossed() const {
    const auto bid = best_bid();
    const auto ask = best_ask();
    return bid.has_value() && ask.has_value() && *bid >= *ask;
}

std::optional<Order> OrderBook::find_order(core::OrderId id) const {
    const auto map_it = orders_by_id_.find(id);
    if (map_it == orders_by_id_.end()) return std::nullopt;

    return *(map_it->second);
}

std::optional<core::Qty> OrderBook::queue_ahead(core::OrderId id) const {
    const auto map_it = orders_by_id_.find(id);
    if (map_it == orders_by_id_.end()) return std::nullopt;

    const auto order_it = map_it->second;

    const core::Side side = order_it->side;
    const core::Price price = order_it->price;

    // A resting order's level always exists.
    if (side == core::Side::Buy) {
        const auto level_it = bids_.find(price);
        return level_it->second.qty_ahead(order_it);
    }
    const auto level_it = asks_.find(price);
    return level_it->second.qty_ahead(order_it);
}

std::optional<core::Price> OrderBook::best_bid() const {
    if (bids_.empty()) return std::nullopt;
    return bids_.begin()->first;
}

std::optional<core::Price> OrderBook::best_ask() const {
    if (asks_.empty()) return std::nullopt;
    return asks_.begin()->first;
}

core::Qty OrderBook::depth_at(core::Side side, core::Price price) const {
    assert(side != core::Side::None && "Side must be Buy or Sell");

    if (side == core::Side::Buy) {
        const auto level_it = bids_.find(price);
        if (level_it == bids_.end()) return core::Qty{0};
        return level_it->second.depth();
    }
    const auto level_it = asks_.find(price);
    if (level_it == asks_.end()) return core::Qty{0};
    return level_it->second.depth();
}

std::span<const DepthLevel> OrderBook::top_levels(
    core::Side side, std::span<DepthLevel> out
) const {
    assert(side != core::Side::None && "Side must be Buy or Sell");

    std::size_t written{0};

    // bids_ and asks_ are different map types, so each side needs its own loop.
    if (side == core::Side::Buy) {
        for (const auto& [price, level] : bids_) {
            if (written == out.size()) break;

            out[written] = DepthLevel{.price = price,
                                      .qty = level.depth(),
                                      .order_count = level.order_count()};
            ++written;
        }
    } else {
        for (const auto& [price, level] : asks_) {
            if (written == out.size()) break;

            out[written] = DepthLevel{.price = price,
                                      .qty = level.depth(),
                                      .order_count = level.order_count()};
            ++written;
        }
    }

    return out.first(written);
}

BookSnapshot OrderBook::snapshot() const {
    BookSnapshot book_snapshot;
    for (const auto& [price, level] : bids_) {
        for (const auto& order : level) {
            book_snapshot.bids.push_back(to_row(order));
        }
    }
    for (const auto& [price, level] : asks_) {
        for (const auto& order : level) {
            book_snapshot.asks.push_back(to_row(order));
        }
    }
    return book_snapshot;
}

void OrderBook::print_book(std::ostream& out) const {
    // Asks print highest first, so the best prices on both sides meet at the spread line.
    for (auto it = asks_.rbegin(); it != asks_.rend(); ++it) {
        out << "ASK " << it->first.value() << " qty=" << it->second.depth().value()
            << " orders=" << it->second.order_count() << '\n';
    }

    if (!asks_.empty() && !bids_.empty()) {
        out << "--- spread " << best_ask()->value() - best_bid()->value()
            << " ---\n";
    }

    for (const auto& [price, level] : bids_) {
        out << "BID " << price.value() << " qty=" << level.depth().value()
            << " orders=" << level.order_count() << '\n';
    }
}

std::optional<InvariantViolation> OrderBook::check_invariants() const {
    std::size_t order_count{0};

    for(const auto& [price, level] : bids_) {
        if (level.empty()) return InvariantViolation::EmptyLevel;

        core::Qty agg_qty{0};
        for (auto it = level.begin(); it != level.end(); ++it) {
            if (it->open_qty <= core::Qty{0}) return InvariantViolation::NonPositiveQty;
            else if (it->side != core::Side::Buy) return InvariantViolation::WrongSide;
            else if (it->price != price) return InvariantViolation::WrongPrice;
            else if (it->time_in_force == TimeInForce::IOC ||
                     it->time_in_force == TimeInForce::FOK)
                     return InvariantViolation::WrongTimeInForce;
            else if ((it->expire_date != core::no_market_date) !=
                     (it->time_in_force == TimeInForce::GTD))
                     return InvariantViolation::WrongExpireDate;

            const auto map_it = orders_by_id_.find(it->id);
            if (map_it == orders_by_id_.end() ||
                &(*map_it->second) != &(*it)) return InvariantViolation::IndexMismatch;

            agg_qty += it->open_qty;
            order_count++;
        }
        if (agg_qty != level.depth()) return InvariantViolation::DepthMismatch;
    }

    for(const auto& [price, level] : asks_) {
        if (level.empty()) return InvariantViolation::EmptyLevel;

        core::Qty agg_qty{0};
        for (auto it = level.begin(); it != level.end(); ++it) {
            if (it->open_qty <= core::Qty{0}) return InvariantViolation::NonPositiveQty;
            else if (it->side != core::Side::Sell) return InvariantViolation::WrongSide;
            else if (it->price != price) return InvariantViolation::WrongPrice;
            else if (it->time_in_force == TimeInForce::IOC ||
                     it->time_in_force == TimeInForce::FOK)
                     return InvariantViolation::WrongTimeInForce;
            else if ((it->expire_date != core::no_market_date) !=
                     (it->time_in_force == TimeInForce::GTD))
                     return InvariantViolation::WrongExpireDate;

            const auto map_it = orders_by_id_.find(it->id);
            if (map_it == orders_by_id_.end() ||
                &(*map_it->second) != &(*it)) return InvariantViolation::IndexMismatch;

            agg_qty += it->open_qty;
            order_count++;
        }
        if (agg_qty != level.depth()) return InvariantViolation::DepthMismatch;
    }

    if (order_count != orders_by_id_.size()) return InvariantViolation::CountMismatch;

    return std::nullopt;
}

void OrderBook::insert_resting(const Order& order) {
    auto& price_level = (order.side == core::Side::Buy) ? bids_[order.price] : asks_[order.price];
    auto it = price_level.add(order);
    orders_by_id_.emplace(order.id, it);
}

Order OrderBook::remove_resting(Level::iterator order_it) {
    const Order removed = *order_it;  // copy first: order_it is invalid once the order is erased

    auto& price_level = (removed.side == core::Side::Buy) ? bids_[removed.price]
                                                          : asks_[removed.price];
    price_level.remove(order_it);

    if (price_level.empty()) {
        if (removed.side == core::Side::Buy) bids_.erase(removed.price);
        else asks_.erase(removed.price);
    }

    orders_by_id_.erase(removed.id);
    return removed;
}

Order OrderBook::reduce_resting(Level::iterator order_it, core::Qty by) {
    auto& price_level = (order_it->side == core::Side::Buy) ? bids_[order_it->price]
                                                            : asks_[order_it->price];
    price_level.reduce(order_it, by);
    return *order_it;
}

Order OrderBook::partial_fill_resting(Level::iterator order_it, core::Qty filled_qty) {
    order_it->executed_qty += filled_qty;
    return reduce_resting(order_it, filled_qty);
}

std::optional<Order> OrderBook::best_front(core::Side side) const {
    const bool is_buy = (side == core::Side::Buy);
    const bool side_empty = is_buy ? bids_.empty() : asks_.empty();
    if (side_empty) return std::nullopt;

    const Level& level = is_buy ? bids_.begin()->second : asks_.begin()->second;
    return *level.begin();
}

OrderBook::MatchOutcome OrderBook::match_orders(
        core::OrderId id,
        core::Side side,
        std::optional<core::Price> limit,
        core::Qty qty,
        core::OwnerId owner,
        SelfMatchGroup group,
        std::optional<SelfMatchMode> mode
) {
    const bool is_buy = (side == core::Side::Buy);
    const core::Side maker_side = is_buy ? core::Side::Sell : core::Side::Buy;
    core::Qty remaining_qty = qty;
    core::Qty traded_qty = core::Qty{0};

    while (remaining_qty > core::Qty{0}) {
        const auto maker = best_front(maker_side);
        if (!maker.has_value()) break;  // the other side is empty
        // The next price is beyond the taker's limit.
        if (limit.has_value() && (is_buy ? *limit < maker->price : *limit > maker->price)) break;

        const MatchOutcome match = (config_.match_rule == MatchRule::Fifo) ?
                                    step_fifo(*maker, id, side, remaining_qty, owner, group, mode) :
                                    step_pro_rata(id, side, remaining_qty, owner, group, mode);

        remaining_qty = match.remaining_qty;
        traded_qty += match.traded_qty;

        if (match.self_match_stop) return {remaining_qty, traded_qty, true};
    }

    return {remaining_qty, traded_qty, false};
}

OrderBook::MatchOutcome OrderBook::step_fifo(
    const Order& maker,
    core::OrderId id,
    core::Side side,
    core::Qty qty,
    core::OwnerId owner,
    SelfMatchGroup group,
    std::optional<SelfMatchMode> mode
) {
    const bool is_buy = (side == core::Side::Buy);
    const core::Side maker_side = is_buy ? core::Side::Sell : core::Side::Buy;
    auto maker_it = (maker_side == core::Side::Buy) ?
                     bids_.begin()->second.front() : asks_.begin()->second.front();
    core::Qty remaining_qty{qty};
    core::Qty traded_qty{0};

    if (mode.has_value() && is_self_match(maker, owner, group)) {
        switch(*mode) {
        case SelfMatchMode::CancelNewest:
            return {remaining_qty, traded_qty, true};
        case SelfMatchMode::CancelOldest: {
            remove_self_match(maker_it);
            return {remaining_qty, traded_qty, false};
        }
        case SelfMatchMode::CancelBoth: {
            remove_self_match(maker_it);
            return {remaining_qty, traded_qty, true};
        }
        case SelfMatchMode::Decrement: {
            const core::Qty cut = std::min(remaining_qty, maker.open_qty);
            if (cut == maker.open_qty) {
                remove_self_match(maker_it);
            } else {
                reduce_self_match(maker_it, cut);
            }
            remaining_qty -= cut;
            return {remaining_qty, traded_qty, remaining_qty == core::Qty{0}};
        }
        }
    }

    const core::Qty fill = std::min(remaining_qty, maker.open_qty);

    trade_resting(maker_it, fill, id, side);

    remaining_qty -= fill;
    traded_qty += fill;
    return {remaining_qty, traded_qty, false};
}

OrderBook::MatchOutcome OrderBook::step_pro_rata(
    core::OrderId id,
    core::Side side,
    core::Qty qty,
    core::OwnerId owner,
    SelfMatchGroup group,
    std::optional<SelfMatchMode> mode
) {
    const bool is_buy = side == core::Side::Buy;
    const core::Side maker_side = is_buy ? core::Side::Sell : core::Side::Buy;
    Level& level = maker_side == core::Side::Buy ?
                   bids_.begin()->second : asks_.begin()->second;
    core::Qty remaining_qty{qty};
    core::Qty traded_qty{0};

    // Self-match, checked once per level before sharing: any own order at the level counts, even
    // one whose share would be 0. Acts on them through their stored iterators, then returns.
    if (mode.has_value()) {
        makers_.clear();
        auto it = level.front();
        for (std::size_t k = 0; k < level.order_count(); ++k, ++it) {
            if (is_self_match(*it, owner, group)) makers_.push_back(it);
        }
        if (!makers_.empty()) {
            switch(*mode) {
            case SelfMatchMode::CancelNewest:
                return {remaining_qty, traded_qty, true};
            case SelfMatchMode::CancelOldest: {
                for (auto maker_it : makers_) remove_self_match(maker_it);
                return {remaining_qty, traded_qty, false};
            }
            case SelfMatchMode::CancelBoth: {
                remove_self_match(makers_[0]);
                return {remaining_qty, traded_qty, true};
            }
            case SelfMatchMode::Decrement: {
                for (auto maker_it : makers_) {
                    const core::Qty cut = std::min(remaining_qty, maker_it->open_qty);
                    if (cut == maker_it->open_qty) {
                        remove_self_match(maker_it);
                    } else {
                        reduce_self_match(maker_it, cut);
                    }
                    remaining_qty -= cut;
                    if (remaining_qty == core::Qty{0}) return {remaining_qty, traded_qty, true};
                }
                return {remaining_qty, traded_qty, false};
            }
            }
        }
    }

    // No own order in the way: work out every share first, then trade from the two lists. The
    // level is never walked again, because a full fill can erase it.
    allocations_.clear();
    makers_.clear();
    auto it = level.front();
    for (std::size_t k = 0; k < level.order_count(); ++k, ++it) {
        allocations_.push_back(Allocation{.open = it->open_qty, .share = core::Qty{0}});
        makers_.push_back(it);
    }

    share_pro_rata(allocations_, qty, config_.pro_rata_minimum);

    for (std::size_t i = 0; i < allocations_.size(); ++i) {
        const core::Qty share = allocations_[i].share;
        if (share > core::Qty{0}) {
            trade_resting(makers_[i], share, id, side);
            remaining_qty -= share;
            traded_qty += share;
        }
    }

    return {remaining_qty, traded_qty, false};
}

void OrderBook::trade_resting(
    Level::iterator maker_it,
    core::Qty fill,
    core::OrderId taker_id,
    core::Side taker_side
) {
    assert(fill > core::Qty{0} && fill <= maker_it->open_qty &&
        "Fill must be greater than zero and no more than the maker's open quantity");

    send(Trade{.seq = core::SeqNum{next_seq_++}, .trade_id = core::TradeId{next_trade_++},
               .maker_id = maker_it->id, .taker_id = taker_id,
               .price = maker_it->price, .qty = fill,
               .aggressor = taker_side, .last = false});

    if (fill == maker_it->open_qty) {
        // The maker is used up.
        const Order removed = remove_resting(maker_it);
        send(OrderRemoved{.seq = core::SeqNum{next_seq_++}, .id = removed.id,
                          .side = removed.side, .price = removed.price,
                          .open_qty = removed.open_qty,
                          .reason = RemoveReason::Filled, .last = false});
    } else {
        // The maker keeps the rest and its place in the queue.
        const Order reduced = partial_fill_resting(maker_it, fill);
        send(OrderReduced{.seq = core::SeqNum{next_seq_++}, .id = reduced.id,
                          .side = reduced.side, .price = reduced.price,
                          .open_qty = reduced.open_qty,
                          .by = fill,
                          .reason = ReduceReason::Filled, .last = false});
    }
}

void OrderBook::remove_self_match(Level::iterator order_it) {
    const Order removed = remove_resting(order_it);
    send(OrderRemoved{.seq = core::SeqNum{next_seq_++}, .id = removed.id,
                      .side = removed.side, .price = removed.price,
                      .open_qty = removed.open_qty,
                      .reason = RemoveReason::SelfMatch, .last = false});
}

void OrderBook::reduce_self_match(Level::iterator order_it, core::Qty by) {
    const Order reduced = reduce_resting(order_it, by);
    send(OrderReduced{.seq = core::SeqNum{next_seq_++}, .id = reduced.id,
                      .side = reduced.side, .price = reduced.price,
                      .open_qty = reduced.open_qty, .by = by,
                      .reason = ReduceReason::SelfMatch, .last = false});
}

bool OrderBook::can_fill(
    core::Side side, std::optional<core::Price> limit, core::Qty needed,
    core::OwnerId owner, SelfMatchGroup group, std::optional<SelfMatchMode> mode
) const {
    const auto side_can_fill = [&](const auto& levels) {
        for (const auto& [price, level] : levels) {
            const auto beyond_limit = limit.has_value() &&
                                      (side == core::Side::Buy ? price > *limit : price < *limit);
            if (beyond_limit) return false;
            if (!mode.has_value()) {
                if (needed <= level.depth()) return true;
                needed -= level.depth();
            } else if (config_.match_rule == MatchRule::ProRata) {
                // Pro-rata: an own order anywhere at the level stops every trade there, unless
                // it is cancelled first (CancelOldest); so only the others count.
                core::Qty others{0};
                for (const Order& order : level) {
                    if (!is_self_match(order, owner, group)) others += order.open_qty;
                    else if (*mode != SelfMatchMode::CancelOldest) return false;
                }
                if (needed <= others) return true;
                needed -= others;
            } else {
                for (const auto& order : level) {
                    if (is_self_match(order, owner, group)) {
                        switch(*mode) {
                        case SelfMatchMode::CancelNewest:
                        case SelfMatchMode::CancelBoth:
                        case SelfMatchMode::Decrement:
                            return false;
                        case SelfMatchMode::CancelOldest:
                            continue;
                        }
                    }
                    if (needed <= order.open_qty) return true;
                    needed -= order.open_qty;
                }
            }
        }
        return false;
    };

    return (side == core::Side::Buy) ? side_can_fill(asks_) : side_can_fill(bids_);
}

std::optional<SelfMatchMode> OrderBook::self_match_mode(std::optional<SelfMatchMode> requested) const {
    if (requested.has_value()) return requested;
    return config_.self_match_default;
}

bool OrderBook::is_self_match(
    const Order& resting,
    core::OwnerId taker_owner,
    SelfMatchGroup taker_group
) {
    return (resting.owner == taker_owner &&
            (resting.self_match_group == no_self_match_group ||
            taker_group == no_self_match_group ||
            resting.self_match_group == taker_group));
}

std::optional<core::Price> OrderBook::protection_limit(core::Side taker_side) const {
    if (!config_.protection_band.has_value()) return std::nullopt;

    const std::optional<core::Price> best_opposite = (taker_side == core::Side::Buy) ?
                                                      best_ask() : best_bid();
    if (!best_opposite.has_value()) return std::nullopt;

    const std::int64_t best = best_opposite->value();
    const std::int64_t band = config_.protection_band->value();

    // Clamp instead of overflowing: max() - band (or min() + band) cannot overflow, because the
    // band is never negative.
    if (taker_side == core::Side::Buy) {
        if (best > std::numeric_limits<std::int64_t>::max() - band) {
            return core::Price{std::numeric_limits<std::int64_t>::max()};
        }
        return core::Price{best + band};
    }

    if (best < std::numeric_limits<std::int64_t>::min() + band) {
        return core::Price{std::numeric_limits<std::int64_t>::min()};
    }
    return core::Price{best - band};
} 

template <typename Event>
void OrderBook::send(const Event& event) {
    in_callback_ = true;
    if constexpr (std::is_same_v<Event, OrderAdded>) {
        listener_->on_added(event);
    } else if constexpr (std::is_same_v<Event, OrderRemoved>) {
        listener_->on_removed(event);
    } else if constexpr (std::is_same_v<Event, OrderReduced>) {
        listener_->on_reduced(event);
    } else if constexpr (std::is_same_v<Event, Trade>) {
        listener_->on_trade(event);
    } else if constexpr (std::is_same_v<Event, OrderAccepted>) {
        listener_->on_accepted(event);
    } else if constexpr (std::is_same_v<Event, OrderEnded>) {
        listener_->on_ended(event);
    } else if constexpr (std::is_same_v<Event, OrderModified>) {
        listener_->on_modified(event);
    } else if constexpr (std::is_same_v<Event, BookCleared>) {
        listener_->on_cleared(event);
    } else {
        static_assert(std::is_same_v<Event, OrderRejected>, "send: unknown event type");
        listener_->on_rejected(event);
    }
    in_callback_ = false;
}

template <typename Result>
Result OrderBook::reject(Operation operation, core::OrderId id, Result reason) {
    send(OrderRejected{.seq = core::SeqNum{next_seq_++}, .operation = operation, .id = id,
                       .reason = reason, .last = true});
    return reason;
}

} // namespace orderbook::book
