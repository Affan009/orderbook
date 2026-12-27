#pragma once

#include <cstdint>

#include "orderbook/core/types.hpp"

namespace orderbook::book {

// What the order's price means. A limit order trades at its price or better and may rest; a
// market order carries no price, takes what the book offers and never rests.
enum class OrderType : std::uint8_t { Limit, Market };

// How long an order stays. GTC rests until cancelled; GFD until the end of its trading day;
// GTD until the end of its expire date; IOC trades what it can and cancels the rest; FOK trades
// in full or not at all.
enum class TimeInForce : std::uint8_t { GTC, IOC, FOK, GFD, GTD };

// What happens when an order would trade with its own firm's resting order: cancel the incoming
// order, the resting one, or both, or cut both by the smaller quantity without a trade.
enum class SelfMatchMode : std::uint8_t { CancelNewest, CancelOldest, CancelBoth, Decrement };

// Splits one firm's orders into groups that may trade with each other. An enum class with no
// named values: any small number is a group, and it never mixes with other numbers.
enum class SelfMatchGroup : std::uint8_t {};

// The order names no group: it counts as its firm's own against every group.
inline constexpr SelfMatchGroup no_self_match_group{0};

// The largest quantity one order may have, in lots; the book refuses more. It keeps the total of a
// price level inside 64 bits: that would take over 9 million orders of this size to overflow.
inline constexpr core::Qty max_order_qty{1'000'000'000'000};

// A resting order in a limit order book.
// Plain struct: each field enforces its own checks.
struct Order {
    core::OrderId id;
    core::OwnerId owner{core::no_owner};   // no_owner for a feed order
    core::Side side;
    // GTC by default, unlike a request (GFD): an Order built without one is treated as a feed
    // order, which only the venue removes. Never IOC or FOK.
    TimeInForce time_in_force{TimeInForce::GTC};
    // A GTD order's last day; no_market_date otherwise.
    core::MarketDate expire_date{core::no_market_date};
    SelfMatchGroup self_match_group{no_self_match_group};
    core::Price price;
    core::Qty open_qty;         // what still waits in the book
    core::Qty executed_qty;     // what has traded so far; the total is open_qty + executed_qty
    core::Timestamp arrival_time;
};

} // namespace orderbook::book
