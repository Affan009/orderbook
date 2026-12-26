#pragma once

// Asks the book every question it can answer, and compares each answer with a plain count over the
// orders that should be in it.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <vector>

#include "orderbook/book/order_book.hpp"

namespace test_utils {

// The levels of one side, counted from its orders, which come best price first.
inline std::vector<orderbook::book::DepthLevel> count_levels(
    const std::vector<orderbook::book::OrderRow>& orders
) {
    std::vector<orderbook::book::DepthLevel> levels;
    for (const orderbook::book::OrderRow& order : orders) {
        if (levels.empty() || levels.back().price != order.price) {
            levels.push_back({.price = order.price, .qty = orderbook::core::Qty{0},
                              .order_count = 0});
        }
        levels.back().qty += order.open_qty;
        ++levels.back().order_count;
    }
    return levels;
}

// find_order and queue_ahead, for every order of one side.
inline bool answers_about_orders(const orderbook::book::OrderBook& book, orderbook::core::Side side,
                                 const std::vector<orderbook::book::OrderRow>& orders) {
    using namespace orderbook::core;
    Qty ahead{0};
    std::optional<Price> price;
    for (const orderbook::book::OrderRow& order : orders) {
        if (order.price != price) ahead = Qty{0};   // the first in line at the next price
        price = order.price;

        const std::optional<orderbook::book::Order> found = book.find_order(order.id);
        if (!found.has_value() || found->id != order.id || found->side != side ||
            found->price != order.price || found->open_qty != order.open_qty ||
            book.queue_ahead(order.id) != ahead) {
            return false;
        }
        ahead += order.open_qty;
    }
    return true;
}

// depth_at, at the price of every level and at the prices next to it.
inline bool answers_about_depth(const orderbook::book::OrderBook& book, orderbook::core::Side side,
                                const std::vector<orderbook::book::DepthLevel>& levels) {
    using namespace orderbook::core;
    if (levels.empty()) return book.depth_at(side, Price{100}) == Qty{0};

    const auto answers_at = [&](std::int64_t price) {
        const auto level = std::ranges::find(levels, Price{price},
                                             &orderbook::book::DepthLevel::price);
        return book.depth_at(side, Price{price}) == (level == levels.end() ? Qty{0} : level->qty);
    };
    return std::ranges::all_of(levels, [&](const orderbook::book::DepthLevel& level) {
        const std::int64_t price = level.price.value();
        const bool is_lowest = (price == std::numeric_limits<std::int64_t>::min());
        const bool is_highest = (price == std::numeric_limits<std::int64_t>::max());
        return answers_at(price) && (is_lowest || answers_at(price - 1)) &&
               (is_highest || answers_at(price + 1));
    });
}

// top_levels, with a buffer of every size from none to one row too many. The rows it does not need
// must stay as they were.
inline bool answers_top_levels(const orderbook::book::OrderBook& book, orderbook::core::Side side,
                               const std::vector<orderbook::book::DepthLevel>& levels) {
    using namespace orderbook::core;
    const orderbook::book::DepthLevel untouched{.price = Price{-1}, .qty = Qty{77},
                                                .order_count = 77};
    for (std::size_t size = 0; size <= levels.size() + 1; ++size) {
        std::vector<orderbook::book::DepthLevel> buffer(size, untouched);
        const auto written = book.top_levels(side, buffer);

        std::vector<orderbook::book::DepthLevel> expected = levels;
        expected.resize(size, untouched);
        if (written.data() != buffer.data() || written.size() != std::min(size, levels.size()) ||
            buffer != expected) {
            return false;
        }
    }
    return true;
}

// `expected` holds the orders that should rest, the first in line first.
inline bool answers_rightly(const orderbook::book::OrderBook& book,
                            const orderbook::book::BookSnapshot& expected) {
    using namespace orderbook::core;
    const auto bids = count_levels(expected.bids);
    const auto asks = count_levels(expected.asks);
    const auto best_bid = bids.empty() ? std::nullopt : std::optional{bids.front().price};
    const auto best_ask = asks.empty() ? std::nullopt : std::optional{asks.front().price};
    const bool crossed = !bids.empty() && !asks.empty() && *best_bid >= *best_ask;

    return book.best_bid() == best_bid && book.best_ask() == best_ask &&
           book.is_crossed() == crossed &&
           answers_about_orders(book, Side::Buy, expected.bids) &&
           answers_about_orders(book, Side::Sell, expected.asks) &&
           answers_about_depth(book, Side::Buy, bids) &&
           answers_about_depth(book, Side::Sell, asks) &&
           answers_top_levels(book, Side::Buy, bids) && answers_top_levels(book, Side::Sell, asks);
}

} // namespace test_utils
