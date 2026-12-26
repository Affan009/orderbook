#pragma once

// A listener's own copy of the book, built from the events alone.

#include <algorithm>
#include <map>
#include <utility>
#include <variant>
#include <vector>

#include "orderbook/book/events.hpp"
#include "orderbook/book/snapshot.hpp"

namespace test_utils {

class EventMirror {
public:
    void read(const orderbook::book::BookEvent& event) {
        using namespace orderbook::book;
        if (const auto* added = std::get_if<OrderAdded>(&event)) {
            const Resting order{added->side, added->price, added->open_qty, ++place_};
            if (!resting_.emplace(added->id, order).second) makes_sense_ = false;
        } else if (const auto* reduced = std::get_if<OrderReduced>(&event)) {
            const auto it = resting_.find(reduced->id);
            if (it == resting_.end() || it->second.open_qty != reduced->open_qty + reduced->by) {
                makes_sense_ = false;
                return;
            }
            it->second.open_qty = reduced->open_qty;
        } else if (const auto* removed = std::get_if<OrderRemoved>(&event)) {
            const auto it = resting_.find(removed->id);
            if (it == resting_.end() || it->second.open_qty != removed->open_qty) {
                makes_sense_ = false;
                return;
            }
            resting_.erase(it);
        } else if (std::holds_alternative<BookCleared>(event)) {
            resting_.clear();
        }
    }

    // Every event so far fits the copy, and the copy equals the book: the same orders, prices and
    // quantities, in the same order.
    bool matches(const orderbook::book::BookSnapshot& snapshot) const {
        return makes_sense_ && matches_side(orderbook::core::Side::Buy, snapshot.bids) &&
               matches_side(orderbook::core::Side::Sell, snapshot.asks);
    }

private:
    struct Resting {
        orderbook::core::Side side;
        orderbook::core::Price price;
        orderbook::core::Qty open_qty;
        int place;   // counts up: an order added later stands behind at its price
    };

    bool matches_side(orderbook::core::Side side,
                      const std::vector<orderbook::book::OrderRow>& rows) const {
        std::vector<std::pair<orderbook::core::OrderId, Resting>> mine;
        for (const auto& [id, order] : resting_) {
            if (order.side == side) mine.emplace_back(id, order);
        }
        std::ranges::sort(mine, [side](const auto& a, const auto& b) {
            if (a.second.price != b.second.price) {
                return (side == orderbook::core::Side::Buy) == (a.second.price > b.second.price);
            }
            return a.second.place < b.second.place;
        });
        return std::ranges::equal(mine, rows, [](const auto& order, const auto& row) {
            return order.first == row.id && order.second.price == row.price &&
                   order.second.open_qty == row.open_qty;
        });
    }

    std::map<orderbook::core::OrderId, Resting> resting_;
    int place_{0};
    bool makes_sense_{true};
};

} // namespace test_utils
