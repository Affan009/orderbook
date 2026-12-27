#pragma once

// Utilities for the book tests: readable printing of every event and result, a listener that
// records every event in order, the owners the tests trade as, and the shared setup for the
// matching tests.

#include <optional>
#include <ostream>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "orderbook/book/order_book.hpp"
#include "orderbook/book/snapshot.hpp"

// ---------- Readable failure messages ----------
// Prices, ids, sequence numbers (StrongType) and quantities (Qty, its own class) print as their
// number (10006, not raw bytes), also inside a std::optional such as best_ask()'s.
namespace orderbook::core {
template <typename Tag>
void PrintTo(const StrongType<Tag>& value, std::ostream* os) {
    *os << value.value();
}
inline void PrintTo(Qty qty, std::ostream* os) { *os << qty.value(); }
} // namespace orderbook::core

// GoogleTest prints unknown structs as raw bytes. These overloads make a failing comparison show
// the fields. They must live in the events' namespace so GoogleTest finds them, and they are
// `inline` because this header is included by more than one test file.
namespace orderbook::book {
inline void PrintTo(const OrderAdded& e, std::ostream* os) {
    *os << "Added{seq=" << e.seq.value() << " id=" << e.id.value()
        << " side=" << static_cast<int>(e.side)
        << " price=" << e.price.value() << " open=" << e.open_qty.value()
        << " last=" << e.last << "}";
}
inline void PrintTo(const OrderReduced& e, std::ostream* os) {
    *os << "Reduced{seq=" << e.seq.value() << " id=" << e.id.value()
        << " side=" << static_cast<int>(e.side)
        << " price=" << e.price.value() << " open=" << e.open_qty.value() << " by=" << e.by.value()
        << " reason=" << static_cast<int>(e.reason) << " last=" << e.last << "}";
}
inline void PrintTo(const OrderRemoved& e, std::ostream* os) {
    *os << "Removed{seq=" << e.seq.value() << " id=" << e.id.value()
        << " side=" << static_cast<int>(e.side)
        << " price=" << e.price.value() << " open=" << e.open_qty.value()
        << " reason=" << static_cast<int>(e.reason) << " last=" << e.last << "}";
}
inline void PrintTo(const OrderRejected& e, std::ostream* os) {
    *os << "Rejected{seq=" << e.seq.value() << " operation=" << static_cast<int>(e.operation)
        << " id=" << e.id.value() << " reason=(alternative " << e.reason.index() << ", value ";
    std::visit([os](auto value) { *os << static_cast<int>(value); }, e.reason);
    *os << ") last=" << e.last << "}";
}
// An unknown taker (no_order_id) prints as "none"; the aggressor prints as 0 Buy,
// 1 Sell, 2 None.
inline void PrintTo(const Trade& e, std::ostream* os) {
    *os << "Trade{seq=" << e.seq.value() << " trade=" << e.trade_id.value()
        << " maker=" << e.maker_id.value() << " taker=";
    if (e.taker_id == orderbook::core::no_order_id) *os << "none";
    else *os << e.taker_id.value();
    *os << " price=" << e.price.value() << " qty=" << e.qty.value()
        << " aggressor=" << static_cast<int>(e.aggressor) << " last=" << e.last << "}";
}
inline void PrintTo(const OrderAccepted& e, std::ostream* os) {
    *os << "Accepted{seq=" << e.seq.value() << " id=" << e.id.value()
        << " side=" << static_cast<int>(e.side)
        << " type=" << static_cast<int>(e.order_type) << " price=";
    if (e.price.has_value()) {
        *os << e.price->value();
    } else {
        *os << "none";   // a market order carries no price
    }
    *os << " total=" << e.total_qty.value()
        << " arrival_ns=" << e.arrival_time.time_since_epoch().count()
        << " tif=" << static_cast<int>(e.time_in_force) << " last=" << e.last << " expire=";
    if (e.expire_date == orderbook::core::no_market_date) {
        *os << "none";
    } else {
        *os << int(e.expire_date.year()) << '-' << unsigned(e.expire_date.month()) << '-'
            << unsigned(e.expire_date.day());
    }
    *os << "}";
}
inline void PrintTo(const OrderEnded& e, std::ostream* os) {
    *os << "Ended{seq=" << e.seq.value() << " id=" << e.id.value()
        << " unfilled=" << e.unfilled_qty.value()
        << " reason=" << static_cast<int>(e.reason) << " last=" << e.last << "}";
}
inline void PrintTo(const OrderModified& e, std::ostream* os) {
    *os << "Modified{seq=" << e.seq.value() << " id=" << e.id.value()
        << " side=" << static_cast<int>(e.side)
        << " type=" << static_cast<int>(e.order_type) << " price=";
    if (e.price.has_value()) {
        *os << e.price->value();
    } else {
        *os << "none";   // a modify to a market order carries no price
    }
    *os << " open=" << e.open_qty.value()
        << " arrival_ns=" << e.arrival_time.time_since_epoch().count() << " last=" << e.last
        << "}";
}
inline void PrintTo(const DepthLevel& row, std::ostream* os) {
    *os << "Level{price=" << row.price.value() << " qty=" << row.qty.value()
        << " orders=" << row.order_count << "}";
}
inline void PrintTo(const OrderRow& row, std::ostream* os) {
    *os << "Row{id=" << row.id.value() << " owner=" << row.owner.value()
        << " tif=" << static_cast<int>(row.time_in_force)
        << " expires=" << static_cast<int>(row.expire_date.year()) << '-'
        << static_cast<unsigned>(row.expire_date.month()) << '-'
        << static_cast<unsigned>(row.expire_date.day())
        << " group=" << static_cast<int>(row.self_match_group)
        << " price=" << row.price.value() << " open=" << row.open_qty.value()
        << " executed=" << row.executed_qty.value()
        << " arrival_ns=" << row.arrival_time.time_since_epoch().count() << "}";
}
inline void PrintTo(const BookSnapshot& snapshot, std::ostream* os) {
    *os << "bids:";
    for (const OrderRow& row : snapshot.bids) { *os << "\n  "; PrintTo(row, os); }
    *os << "\nasks:";
    for (const OrderRow& row : snapshot.asks) { *os << "\n  "; PrintTo(row, os); }
}
inline void PrintTo(const BookCleared& e, std::ostream* os) {
    *os << "Cleared{seq=" << e.seq.value() << " last=" << e.last << "}";
}
// Results print by name, so a failed result check reads "Rested vs Filled", not two numbers.
inline void PrintTo(SubmitResult r, std::ostream* os) {
    switch (r) {
        case SubmitResult::Rested: *os << "Rested"; return;
        case SubmitResult::PartiallyFilled: *os << "PartiallyFilled"; return;
        case SubmitResult::Filled: *os << "Filled"; return;
        case SubmitResult::Cancelled: *os << "Cancelled"; return;
        case SubmitResult::DuplicateOrderId: *os << "DuplicateOrderId"; return;
        case SubmitResult::ZeroQuantity: *os << "ZeroQuantity"; return;
        case SubmitResult::QuantityTooLarge: *os << "QuantityTooLarge"; return;
        case SubmitResult::InvalidOrderId: *os << "InvalidOrderId"; return;
        case SubmitResult::InvalidSide: *os << "InvalidSide"; return;
        case SubmitResult::MarketWithPrice: *os << "MarketWithPrice"; return;
        case SubmitResult::MissingPrice: *os << "MissingPrice"; return;
        case SubmitResult::MissingExpireDate: *os << "MissingExpireDate"; return;
        case SubmitResult::DateWithoutGtd: *os << "DateWithoutGtd"; return;
        case SubmitResult::InvalidExpireDate: *os << "InvalidExpireDate"; return;
        case SubmitResult::InvalidOwnerId: *os << "InvalidOwnerId"; return;
    }
    *os << "SubmitResult(" << static_cast<int>(r) << ")";
}
inline void PrintTo(ModifyResult r, std::ostream* os) {
    switch (r) {
        case ModifyResult::Unchanged: *os << "Unchanged"; return;
        case ModifyResult::KeptPriority: *os << "KeptPriority"; return;
        case ModifyResult::LostPriority: *os << "LostPriority"; return;
        case ModifyResult::PartiallyFilled: *os << "PartiallyFilled"; return;
        case ModifyResult::Filled: *os << "Filled"; return;
        case ModifyResult::Cancelled: *os << "Cancelled"; return;
        case ModifyResult::UnknownOrderId: *os << "UnknownOrderId"; return;
        case ModifyResult::ZeroQuantity: *os << "ZeroQuantity"; return;
        case ModifyResult::QuantityTooLarge: *os << "QuantityTooLarge"; return;
        case ModifyResult::MarketWithPrice: *os << "MarketWithPrice"; return;
        case ModifyResult::MissingPrice: *os << "MissingPrice"; return;
        case ModifyResult::InvalidOwnerId: *os << "InvalidOwnerId"; return;
    }
    *os << "ModifyResult(" << static_cast<int>(r) << ")";
}
inline void PrintTo(CancelResult r, std::ostream* os) {
    switch (r) {
        case CancelResult::Cancelled: *os << "Cancelled"; return;
        case CancelResult::UnknownOrderId: *os << "UnknownOrderId"; return;
        case CancelResult::InvalidOwnerId: *os << "InvalidOwnerId"; return;
    }
    *os << "CancelResult(" << static_cast<int>(r) << ")";
}
inline void PrintTo(ApplyExecuteResult r, std::ostream* os) {
    switch (r) {
        case ApplyExecuteResult::PartiallyFilled: *os << "PartiallyFilled"; return;
        case ApplyExecuteResult::Filled: *os << "Filled"; return;
        case ApplyExecuteResult::Overfilled: *os << "Overfilled"; return;
        case ApplyExecuteResult::UnknownOrderId: *os << "UnknownOrderId"; return;
        case ApplyExecuteResult::ZeroQuantity: *os << "ZeroQuantity"; return;
    }
    *os << "ApplyExecuteResult(" << static_cast<int>(r) << ")";
}

// The self-match mode and group print as their number.
inline void PrintTo(SelfMatchMode mode, std::ostream* os) {
    *os << "SelfMatchMode(" << static_cast<int>(mode) << ")";
}
inline void PrintTo(SelfMatchGroup group, std::ostream* os) {
    *os << "SelfMatchGroup(" << static_cast<int>(group) << ")";
}

// ---------- Test-only access to the book's private storage ----------
// OrderBook declares `friend struct OrderBookTestAccess;`. Production code never touches it. The
// invariant tests use it to break the book on purpose; set_owner below uses it to give a
// feed-added order an owner.
struct OrderBookTestAccess {
    static auto& bids(OrderBook& book) { return book.bids_; }
    static auto& asks(OrderBook& book) { return book.asks_; }
    static auto& orders_by_id(OrderBook& book) { return book.orders_by_id_; }
};
} // namespace orderbook::book

namespace test_utils {

// The owners the tests trade as: every trader request names one. test_owner places the tests'
// orders; other_owner is a second firm, for the wrong-owner checks.
inline constexpr orderbook::core::OwnerId test_owner{1};
inline constexpr orderbook::core::OwnerId other_owner{2};

// Gives a resting order an owner, in place. apply_add stores no owner (a feed order), and a trader
// call acts only on its owner's orders, so a test that cancels or modifies an order added through
// apply_add sets its owner first. Sends no event, so sequence numbers stay as they were; a submit
// would place the same order with two events.
inline void set_owner(orderbook::book::OrderBook& book, orderbook::core::OrderId id,
                      orderbook::core::OwnerId owner) {
    orderbook::book::OrderBookTestAccess::orders_by_id(book).at(id)->owner = owner;
}

// Writes down every event it receives, in order, as BookEvents (one value holding any event).
class RecordingListener final : public orderbook::book::OrderBookListener {
public:
    using OrderAdded = orderbook::book::OrderAdded;
    using OrderReduced = orderbook::book::OrderReduced;
    using OrderRemoved = orderbook::book::OrderRemoved;
    using OrderRejected = orderbook::book::OrderRejected;
    using Trade = orderbook::book::Trade;
    using OrderAccepted = orderbook::book::OrderAccepted;
    using OrderEnded = orderbook::book::OrderEnded;
    using OrderModified = orderbook::book::OrderModified;
    using BookCleared = orderbook::book::BookCleared;

    void on_added(const OrderAdded& e) noexcept override { events.emplace_back(e); }
    void on_reduced(const OrderReduced& e) noexcept override { events.emplace_back(e); }
    void on_removed(const OrderRemoved& e) noexcept override { events.emplace_back(e); }
    void on_rejected(const OrderRejected& e) noexcept override { events.emplace_back(e); }
    void on_trade(const Trade& e) noexcept override { events.emplace_back(e); }
    void on_accepted(const OrderAccepted& e) noexcept override { events.emplace_back(e); }
    void on_ended(const OrderEnded& e) noexcept override { events.emplace_back(e); }
    void on_modified(const OrderModified& e) noexcept override { events.emplace_back(e); }
    void on_cleared(const BookCleared& e) noexcept override { events.emplace_back(e); }

    std::vector<orderbook::book::BookEvent> events;
};

// Shared setup for the matching tests (submit, sweep, execute, modify): a book with a recording
// listener.
class MatchingBook : public ::testing::Test {
protected:
    // Puts a resting order on the book through the book-builder entry (tested on its own), owned
    // by test_owner so trader calls can act on it, then forgets its event, so each test's list
    // holds only what the tested call sent. The sequence number still moves on: one setup order
    // uses seq 1, two use 1 and 2.
    void rest(orderbook::core::OrderId id, orderbook::core::Side side, orderbook::core::Price price,
              orderbook::core::Qty open_qty, orderbook::core::Timestamp time) {
        ASSERT_EQ(book.apply_add(id, side, price, open_qty, time),
                  orderbook::book::ApplyAddResult::Accepted);
        set_owner(book, id, test_owner);
        recorder.events.clear();
    }

    // After every submit: the book is not crossed and its structure is intact.
    void expect_sound_book() const {
        EXPECT_FALSE(book.is_crossed());
        EXPECT_EQ(book.check_invariants(), std::nullopt);
    }

    RecordingListener recorder;
    orderbook::book::OrderBook book{recorder};
};

} // namespace test_utils
