#pragma once

#include <vector>

#include "orderbook/book/order.hpp"
#include "orderbook/core/types.hpp"

namespace orderbook::book {

// One resting order as a snapshot shows it. Kept apart from Order, so the book can change how
// it stores orders without changing the snapshot. The side is the list the row is in.
struct OrderRow {
    core::OrderId id;
    core::OwnerId owner;
    TimeInForce time_in_force;
    core::MarketDate expire_date;
    SelfMatchGroup self_match_group;
    core::Price price;
    core::Qty open_qty;
    core::Qty executed_qty;
    core::Timestamp arrival_time;

    bool operator==(const OrderRow&) const = default;
};

// A copy of every order resting in the book, taken when snapshot is called. In each list the
// best price comes first, and orders at the same price are oldest first.
struct BookSnapshot {
    std::vector<OrderRow> bids;
    std::vector<OrderRow> asks;

    bool operator==(const BookSnapshot&) const = default;
};

} // namespace orderbook::book
