#pragma once

#include <span>

#include "orderbook/core/types.hpp"

namespace orderbook::book {

// One order's part in a pro-rata match: what it has open, and the share it is given.
struct Allocation {
    core::Qty open;
    core::Qty share;
};

// Shares the incoming quantity among the orders of one price level, in proportion to their
// open quantity (CME's pro-rata with a minimum). The allocations must be in queue order,
// oldest first; any share already in them is overwritten.
// Shares round down, and one under the minimum becomes 0. What is left goes to the oldest
// orders, with no minimum. If the incoming quantity covers the level, every order fills.
void share_pro_rata(
    std::span<Allocation> allocations,
    core::Qty incoming,
    core::Qty minimum
);

} // namespace orderbook::book
