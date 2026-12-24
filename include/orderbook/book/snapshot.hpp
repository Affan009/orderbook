#pragma once

#include <cstdint>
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

// One number for everything in the snapshot: equal snapshots always give equal hashes, and
// different ones almost surely give different hashes. It reads every row, so use it at
// checkpoints, not after every event.
std::uint64_t state_hash(const BookSnapshot& snapshot);

// The same, but only from what a public feed shows: id, side, price, open quantity and queue
// order. A trader who rebuilt the book from the feed can compare theirs with the exchange's.
std::uint64_t public_state_hash(const BookSnapshot& snapshot);

} // namespace orderbook::book
