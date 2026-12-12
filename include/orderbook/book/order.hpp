#pragma once

#include <cstdint>

#include "orderbook/core/types.hpp"

namespace orderbook::book {

// What the order's price means. A limit order trades at its price or better and may rest; a
// market order carries no price, takes what the book offers and never rests.
enum class OrderType : std::uint8_t { Limit, Market };

// How long an order stays. GTC rests until cancelled; IOC trades what it can and cancels the
// rest; FOK trades in full or not at all.
enum class TimeInForce : std::uint8_t { GTC, IOC, FOK };

// A resting order in a limit order book.
// Plain struct: each field enforces its own checks.
struct Order {
    core::OrderId id;
    core::Side side;
    core::Price price;
    core::Qty open_qty;         // what still waits in the book
    core::Qty executed_qty;     // what has traded so far; the total is open_qty + executed_qty
    core::Timestamp arrival_time;
};

} // namespace orderbook::book
