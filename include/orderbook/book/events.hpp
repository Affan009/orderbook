#pragma once

#include <cstdint>
#include <optional>
#include <variant>

#include "orderbook/book/order.hpp"
#include "orderbook/book/results.hpp"
#include "orderbook/core/types.hpp"

namespace orderbook::book {

// Tells the reason an order was removed.
enum class RemoveReason : std::uint8_t {
    Cancelled, Modified, Reduced,
    Replaced, Filled, Expired, SelfMatch
};

// Tells the reason an order's quantity was reduced.
enum class ReduceReason : std::uint8_t { Reduced, Modified, Filled, SelfMatch };

// Tells the reason an order ended without ever resting in the book.
enum class EndReason : std::uint8_t {
    Filled, NoLiquidity, InsufficientQty,
    ProtectionLimit, SelfMatch
};

// Tells which call a rejection came from (Modify: the trader's modify_order).
enum class Operation : std::uint8_t {
    Submit, Cancel, Modify, ApplyAdd, ApplyModify,
    ApplyReplace, ApplyReduce, ApplyCancel, ApplyExecute
};

// Holds the result value the rejected call returned: one of the nine result enums.
using RejectReason = std::variant<
    SubmitResult, CancelResult, ModifyResult, ApplyAddResult, ApplyCancelResult,
    ApplyModifyResult, ApplyReduceResult, ApplyReplaceResult, ApplyExecuteResult
>;

// An order joined the book.
struct OrderAdded {
    core::SeqNum seq;
    core::OrderId id;
    core::Side side;
    core::Price price;
    core::Qty open_qty;
    bool last;

    bool operator==(const OrderAdded&) const = default;
};

// An order's quantity went down; it keeps its place in the queue.
struct OrderReduced {
    core::SeqNum seq;
    core::OrderId id;
    core::Side side;
    core::Price price;
    core::Qty open_qty;   // what remains in the book after the cut
    core::Qty by;         // what was taken off
    ReduceReason reason;
    bool last;

    bool operator==(const OrderReduced&) const = default;
};

// An order left the book.
struct OrderRemoved {
    core::SeqNum seq;
    core::OrderId id;
    core::Side side;
    core::Price price;
    core::Qty open_qty;   // what was still open when it left
    RemoveReason reason;
    bool last;

    bool operator==(const OrderRemoved&) const = default;
};

// A call was refused; the book did not change.
struct OrderRejected {
    core::SeqNum seq;
    Operation operation;
    core::OrderId id;
    RejectReason reason;
    bool last;

    bool operator==(const OrderRejected&) const = default;
};

// Two orders traded: the resting maker and the incoming taker.
struct Trade {
    core::SeqNum seq;
    core::TradeId trade_id;
    core::OrderId maker_id;
    core::OrderId taker_id; // can be "no_order_id"
    core::Price price;      // price the trade happened at
    core::Qty qty;
    core::Side aggressor;   // taker's side (can be None)
    bool last;

    bool operator==(const Trade&) const = default;
};

// An order passed submit_order's checks; carries the whole request, sent before any trade.
struct OrderAccepted {
    core::SeqNum seq;
    core::OrderId id;
    std::optional<core::Price> price;   // as sent: empty for a market order
    core::Qty total_qty;
    core::Timestamp arrival_time;
    core::Side side;
    OrderType order_type{OrderType::Limit};
    TimeInForce time_in_force{TimeInForce::GFD};
    bool last;
    core::MarketDate expire_date{core::no_market_date};

    bool operator==(const OrderAccepted&) const = default;
};

// An accepted order finished without ever resting in the book.
struct OrderEnded {
    core::SeqNum seq;
    core::OrderId id;
    core::Qty unfilled_qty;   // 0 when filled, or when a Decrement used it up: read reason
    EndReason reason;
    bool last;

    bool operator==(const OrderEnded&) const = default;
};

// A trader's modify was accepted; the book changes follow.
struct OrderModified {
    core::SeqNum seq;
    core::OrderId id;
    std::optional<core::Price> price;
    core::Qty open_qty;   // what is open after the modify: the new total minus what traded
    core::Timestamp arrival_time;
    core::Side side;
    OrderType order_type{OrderType::Limit};
    bool last;

    bool operator==(const OrderModified&) const = default;
};

// The book was emptied at a feed's request (a snapshot follows, the venue reset, or a new day).
// One event, sent even when the book was already empty; no OrderRemoved is sent per order.
struct BookCleared {
    core::SeqNum seq;
    bool last;

    bool operator==(const BookCleared&) const = default;
};

// Any one of the events: for code that keeps or forwards a single stream of them.
using BookEvent = std::variant<
    OrderAdded, OrderReduced, OrderRemoved, OrderRejected,
    Trade, OrderAccepted, OrderEnded, OrderModified, BookCleared
>;

} // namespace orderbook::book
