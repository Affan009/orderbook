#include <chrono>
#include <cstdint>
#include <initializer_list>
#include <map>
#include <ostream>
#include <type_traits>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "orderbook/book/order_book.hpp"
#include "test_utils.hpp"

using namespace std::chrono_literals;
using namespace orderbook::core;
using orderbook::book::ApplyAddResult;
using orderbook::book::ApplyCancelResult;
using orderbook::book::ApplyModifyResult;
using orderbook::book::ApplyReduceResult;
using orderbook::book::ApplyReplaceResult;
using orderbook::book::BookEvent;
using orderbook::book::CancelResult;
using orderbook::book::EndReason;
using orderbook::book::ModifyResult;
using orderbook::book::NullListener;
using orderbook::book::Operation;
using orderbook::book::OrderAccepted;
using orderbook::book::OrderAdded;
using orderbook::book::OrderBook;
using orderbook::book::OrderBookListener;
using orderbook::book::OrderEnded;
using orderbook::book::OrderModified;
using orderbook::book::OrderReduced;
using orderbook::book::OrderRejected;
using orderbook::book::OrderRemoved;
using orderbook::book::ReduceReason;
using orderbook::book::RemoveReason;
using orderbook::book::SubmitResult;
using orderbook::book::Trade;

using test_utils::RecordingListener;
using test_utils::test_owner;

// ---------- Shared setup ----------
// A book with a recording listener attached and no orders. The listener is declared first so it
// exists before the book that points to it (members are built in declaration order).
class EventBook : public ::testing::Test {
protected:
    RecordingListener recorder;
    OrderBook book{recorder};
};

// ---------- Changes to the book ----------

TEST_F(EventBook, ApplyAddSendsOrderAdded) {
    ASSERT_EQ(book.apply_add(OrderId{1}, Side::Buy, Price{18742}, Qty{100}, Timestamp{1ns}),
              ApplyAddResult::Accepted);

    const std::vector<BookEvent> expected{
        OrderAdded{.seq = SeqNum{1}, .id = OrderId{1}, .side = Side::Buy, .price = Price{18742},
                   .open_qty = Qty{100},
                   .last = true},
    };
    EXPECT_EQ(recorder.events, expected);
}

// Sequence numbers count every event of this book, from 1, with no gaps.
TEST_F(EventBook, SequenceNumbersCountEveryEventFromOne) {
    ASSERT_EQ(book.apply_add(OrderId{1}, Side::Buy, Price{18742}, Qty{100}, Timestamp{1ns}),
              ApplyAddResult::Accepted);
    ASSERT_EQ(book.apply_add(OrderId{10}, Side::Sell, Price{18745}, Qty{75}, Timestamp{2ns}),
              ApplyAddResult::Accepted);
    ASSERT_EQ(book.apply_cancel(OrderId{1}), ApplyCancelResult::Cancelled);

    const std::vector<BookEvent> expected{
        OrderAdded{.seq = SeqNum{1}, .id = OrderId{1}, .side = Side::Buy, .price = Price{18742},
                   .open_qty = Qty{100},
                   .last = true},
        OrderAdded{.seq = SeqNum{2}, .id = OrderId{10}, .side = Side::Sell, .price = Price{18745},
                   .open_qty = Qty{75},
                   .last = true},
        OrderRemoved{.seq = SeqNum{3}, .id = OrderId{1}, .side = Side::Buy, .price = Price{18742},
                     .open_qty = Qty{100},
                     .reason = RemoveReason::Cancelled, .last = true},
    };
    EXPECT_EQ(recorder.events, expected);
}

// 100 - 40 = 60 remain; the event carries both what remains and what was taken off.
TEST_F(EventBook, PartialApplyReduceSendsReduced) {
    ASSERT_EQ(book.apply_add(OrderId{1}, Side::Buy, Price{18742}, Qty{100}, Timestamp{1ns}),
              ApplyAddResult::Accepted);
    ASSERT_EQ(book.apply_reduce(OrderId{1}, Qty{40}), ApplyReduceResult::Reduced);

    const std::vector<BookEvent> expected{
        OrderAdded{.seq = SeqNum{1}, .id = OrderId{1}, .side = Side::Buy, .price = Price{18742},
                   .open_qty = Qty{100},
                   .last = true},
        OrderReduced{.seq = SeqNum{2}, .id = OrderId{1}, .side = Side::Buy, .price = Price{18742},
                     .open_qty = Qty{60},
                     .by = Qty{40}, .reason = ReduceReason::Reduced, .last = true},
    };
    EXPECT_EQ(recorder.events, expected);
}

// A cancel reports what was still resting (70 after a reduce of 30), not the original 100.
TEST_F(EventBook, ApplyCancelReportsTheQuantityThatLeftTheBook) {
    ASSERT_EQ(book.apply_add(OrderId{1}, Side::Buy, Price{18742}, Qty{100}, Timestamp{1ns}),
              ApplyAddResult::Accepted);
    ASSERT_EQ(book.apply_reduce(OrderId{1}, Qty{30}), ApplyReduceResult::Reduced);
    ASSERT_EQ(book.apply_cancel(OrderId{1}), ApplyCancelResult::Cancelled);

    const std::vector<BookEvent> expected{
        OrderAdded{.seq = SeqNum{1}, .id = OrderId{1}, .side = Side::Buy, .price = Price{18742},
                   .open_qty = Qty{100},
                   .last = true},
        OrderReduced{.seq = SeqNum{2}, .id = OrderId{1}, .side = Side::Buy, .price = Price{18742},
                     .open_qty = Qty{70},
                     .by = Qty{30}, .reason = ReduceReason::Reduced, .last = true},
        OrderRemoved{.seq = SeqNum{3}, .id = OrderId{1}, .side = Side::Buy, .price = Price{18742},
                     .open_qty = Qty{70},
                     .reason = RemoveReason::Cancelled, .last = true},
    };
    EXPECT_EQ(recorder.events, expected);
}

// Taking more than remains (150 of 100) removes the order; open_qty reports the 100 that left
// the book.
TEST_F(EventBook, ApplyReduceTakingTheWholeOrderSendsRemoved) {
    ASSERT_EQ(book.apply_add(OrderId{1}, Side::Buy, Price{18742}, Qty{100}, Timestamp{1ns}),
              ApplyAddResult::Accepted);
    ASSERT_EQ(book.apply_reduce(OrderId{1}, Qty{150}), ApplyReduceResult::OverReduced);

    const std::vector<BookEvent> expected{
        OrderAdded{.seq = SeqNum{1}, .id = OrderId{1}, .side = Side::Buy, .price = Price{18742},
                   .open_qty = Qty{100}, .last = true},
        OrderRemoved{.seq = SeqNum{2}, .id = OrderId{1}, .side = Side::Buy, .price = Price{18742},
                     .open_qty = Qty{100}, .reason = RemoveReason::Reduced, .last = true},
    };
    EXPECT_EQ(recorder.events, expected);
}

// Same price, 100 -> 60: the order keeps its place, so this is a reduction by 40, not a removal.
// The reason is Modified (the call that caused it), not Reduced.
TEST_F(EventBook, ApplyModifyDownAtSamePriceSendsReduced) {
    ASSERT_EQ(book.apply_add(OrderId{1}, Side::Buy, Price{18742}, Qty{100}, Timestamp{1ns}),
              ApplyAddResult::Accepted);
    ASSERT_EQ(book.apply_modify(OrderId{1}, Price{18742}, Qty{60}, Timestamp{2ns}),
              ApplyModifyResult::Modified);

    const std::vector<BookEvent> expected{
        OrderAdded{.seq = SeqNum{1}, .id = OrderId{1}, .side = Side::Buy, .price = Price{18742},
                   .open_qty = Qty{100},
                   .last = true},
        OrderReduced{.seq = SeqNum{2}, .id = OrderId{1}, .side = Side::Buy, .price = Price{18742},
                     .open_qty = Qty{60},
                     .by = Qty{40}, .reason = ReduceReason::Modified, .last = true},
    };
    EXPECT_EQ(recorder.events, expected);
}

// Same price and same quantity: the call succeeds but nothing changed, so nothing is sent.
TEST_F(EventBook, ApplyModifyWithNoChangeSendsNothing) {
    ASSERT_EQ(book.apply_add(OrderId{1}, Side::Buy, Price{18742}, Qty{100}, Timestamp{1ns}),
              ApplyAddResult::Accepted);
    ASSERT_EQ(book.apply_modify(OrderId{1}, Price{18742}, Qty{100}, Timestamp{2ns}),
              ApplyModifyResult::Modified);

    EXPECT_EQ(recorder.events.size(), 1u);  // only the Added from the setup line
}

// Same price, 100 -> 150: a larger quantity loses its place, so the order is removed and added
// again.
TEST_F(EventBook, ApplyModifyUpSendsRemovedThenAdded) {
    ASSERT_EQ(book.apply_add(OrderId{1}, Side::Buy, Price{18742}, Qty{100}, Timestamp{1ns}),
              ApplyAddResult::Accepted);
    ASSERT_EQ(book.apply_modify(OrderId{1}, Price{18742}, Qty{150}, Timestamp{2ns}),
              ApplyModifyResult::Modified);

    const std::vector<BookEvent> expected{
        OrderAdded{.seq = SeqNum{1}, .id = OrderId{1}, .side = Side::Buy, .price = Price{18742},
                   .open_qty = Qty{100}, .last = true},
        OrderRemoved{.seq = SeqNum{2}, .id = OrderId{1}, .side = Side::Buy, .price = Price{18742},
                     .open_qty = Qty{100}, .reason = RemoveReason::Modified, .last = false},
        OrderAdded{.seq = SeqNum{3}, .id = OrderId{1}, .side = Side::Buy, .price = Price{18742},
                   .open_qty = Qty{150}, .last = true},
    };
    EXPECT_EQ(recorder.events, expected);
}

// The sell side, and a price change: removed at the old price, then added at the new one.
TEST_F(EventBook, ApplyModifyToNewPriceSendsRemovedThenAdded) {
    ASSERT_EQ(book.apply_add(OrderId{10}, Side::Sell, Price{18745}, Qty{75}, Timestamp{1ns}),
              ApplyAddResult::Accepted);
    ASSERT_EQ(book.apply_modify(OrderId{10}, Price{18744}, Qty{75}, Timestamp{2ns}),
              ApplyModifyResult::Modified);

    const std::vector<BookEvent> expected{
        OrderAdded{.seq = SeqNum{1}, .id = OrderId{10}, .side = Side::Sell, .price = Price{18745},
                   .open_qty = Qty{75},
                   .last = true},
        OrderRemoved{.seq = SeqNum{2}, .id = OrderId{10}, .side = Side::Sell, .price = Price{18745},
                     .open_qty = Qty{75},
                     .reason = RemoveReason::Modified, .last = false},
        OrderAdded{.seq = SeqNum{3}, .id = OrderId{10}, .side = Side::Sell, .price = Price{18744},
                   .open_qty = Qty{75},
                   .last = true},
    };
    EXPECT_EQ(recorder.events, expected);
}

// Replace: the old id leaves (reason Replaced), the new id arrives with the new price and quantity.
TEST_F(EventBook, ApplyReplaceSendsRemovedOldThenAddedNew) {
    ASSERT_EQ(book.apply_add(OrderId{1}, Side::Buy, Price{18742}, Qty{100}, Timestamp{1ns}),
              ApplyAddResult::Accepted);
    ASSERT_EQ(book.apply_replace(OrderId{1}, OrderId{20}, Price{18743}, Qty{80}, Timestamp{2ns}),
              ApplyReplaceResult::Replaced);

    const std::vector<BookEvent> expected{
        OrderAdded{.seq = SeqNum{1}, .id = OrderId{1}, .side = Side::Buy, .price = Price{18742},
                   .open_qty = Qty{100},
                   .last = true},
        OrderRemoved{.seq = SeqNum{2}, .id = OrderId{1}, .side = Side::Buy, .price = Price{18742},
                     .open_qty = Qty{100},
                     .reason = RemoveReason::Replaced, .last = false},
        OrderAdded{.seq = SeqNum{3}, .id = OrderId{20}, .side = Side::Buy, .price = Price{18743},
                   .open_qty = Qty{80},
                   .last = true},
    };
    EXPECT_EQ(recorder.events, expected);
}

// A replace may keep the same id (the book allows it); the events look the same with one id.
TEST_F(EventBook, ApplyReplaceKeepingTheSameIdSendsRemovedThenAdded) {
    ASSERT_EQ(book.apply_add(OrderId{1}, Side::Buy, Price{18742}, Qty{100}, Timestamp{1ns}),
              ApplyAddResult::Accepted);
    ASSERT_EQ(book.apply_replace(OrderId{1}, OrderId{1}, Price{18741}, Qty{50}, Timestamp{2ns}),
              ApplyReplaceResult::Replaced);

    const std::vector<BookEvent> expected{
        OrderAdded{.seq = SeqNum{1}, .id = OrderId{1}, .side = Side::Buy, .price = Price{18742},
                   .open_qty = Qty{100},
                   .last = true},
        OrderRemoved{.seq = SeqNum{2}, .id = OrderId{1}, .side = Side::Buy, .price = Price{18742},
                     .open_qty = Qty{100},
                     .reason = RemoveReason::Replaced, .last = false},
        OrderAdded{.seq = SeqNum{3}, .id = OrderId{1}, .side = Side::Buy, .price = Price{18741},
                   .open_qty = Qty{50},
                   .last = true},
    };
    EXPECT_EQ(recorder.events, expected);
}

// ---------- Rejections: exactly one event, and the book is unchanged ----------

TEST_F(EventBook, RejectedApplyAddSendsOneRejectedAndChangesNothing) {
    ASSERT_EQ(book.apply_add(OrderId{1}, Side::Buy, Price{18742}, Qty{100}, Timestamp{1ns}),
              ApplyAddResult::Accepted);
    ASSERT_EQ(book.apply_add(OrderId{1}, Side::Sell, Price{18750}, Qty{10}, Timestamp{2ns}),
              ApplyAddResult::DuplicateOrderId);

    const std::vector<BookEvent> expected{
        OrderAdded{.seq = SeqNum{1}, .id = OrderId{1}, .side = Side::Buy, .price = Price{18742},
                   .open_qty = Qty{100},
                   .last = true},
        OrderRejected{.seq = SeqNum{2}, .operation = Operation::ApplyAdd, .id = OrderId{1},
                      .reason = ApplyAddResult::DuplicateOrderId, .last = true},
    };
    EXPECT_EQ(recorder.events, expected);

    const auto order = book.find_order(OrderId{1});
    ASSERT_TRUE(order.has_value());
    EXPECT_EQ(order->side, Side::Buy);
    EXPECT_EQ(order->open_qty, Qty{100});
    EXPECT_EQ(book.depth_at(Side::Sell, Price{18750}), Qty{0});
    EXPECT_FALSE(book.check_invariants().has_value());
}

TEST_F(EventBook, RejectedApplyAddWithZeroQuantity) {
    ASSERT_EQ(book.apply_add(OrderId{5}, Side::Buy, Price{18742}, Qty{0}, Timestamp{1ns}),
              ApplyAddResult::ZeroQuantity);

    const std::vector<BookEvent> expected{
        OrderRejected{.seq = SeqNum{1}, .operation = Operation::ApplyAdd, .id = OrderId{5},
                      .reason = ApplyAddResult::ZeroQuantity, .last = true},
    };
    EXPECT_EQ(recorder.events, expected);
    EXPECT_FALSE(book.best_bid().has_value());
}

// The id may be unknown, so a rejection carries no side or price: only what the call named.
TEST_F(EventBook, RejectedApplyCancelOfUnknownId) {
    ASSERT_EQ(book.apply_cancel(OrderId{99}), ApplyCancelResult::UnknownOrderId);

    const std::vector<BookEvent> expected{
        OrderRejected{.seq = SeqNum{1}, .operation = Operation::ApplyCancel, .id = OrderId{99},
                      .reason = ApplyCancelResult::UnknownOrderId, .last = true},
    };
    EXPECT_EQ(recorder.events, expected);
}

TEST_F(EventBook, RejectedApplyModifies) {
    ASSERT_EQ(book.apply_add(OrderId{1}, Side::Buy, Price{18742}, Qty{100}, Timestamp{1ns}),
              ApplyAddResult::Accepted);
    ASSERT_EQ(book.apply_modify(OrderId{99}, Price{18742}, Qty{50}, Timestamp{2ns}),
              ApplyModifyResult::UnknownOrderId);
    ASSERT_EQ(book.apply_modify(OrderId{1}, Price{18742}, Qty{0}, Timestamp{3ns}),
              ApplyModifyResult::ZeroQuantity);

    const std::vector<BookEvent> expected{
        OrderAdded{.seq = SeqNum{1}, .id = OrderId{1}, .side = Side::Buy, .price = Price{18742},
                   .open_qty = Qty{100},
                   .last = true},
        OrderRejected{.seq = SeqNum{2}, .operation = Operation::ApplyModify, .id = OrderId{99},
                      .reason = ApplyModifyResult::UnknownOrderId, .last = true},
        OrderRejected{.seq = SeqNum{3}, .operation = Operation::ApplyModify, .id = OrderId{1},
                      .reason = ApplyModifyResult::ZeroQuantity, .last = true},
    };
    EXPECT_EQ(recorder.events, expected);
    EXPECT_EQ(book.depth_at(Side::Buy, Price{18742}), Qty{100});
}

TEST_F(EventBook, RejectedApplyReduces) {
    ASSERT_EQ(book.apply_add(OrderId{1}, Side::Buy, Price{18742}, Qty{100}, Timestamp{1ns}),
              ApplyAddResult::Accepted);
    ASSERT_EQ(book.apply_reduce(OrderId{99}, Qty{10}), ApplyReduceResult::UnknownOrderId);
    ASSERT_EQ(book.apply_reduce(OrderId{1}, Qty{0}), ApplyReduceResult::ZeroQuantity);

    const std::vector<BookEvent> expected{
        OrderAdded{.seq = SeqNum{1}, .id = OrderId{1}, .side = Side::Buy, .price = Price{18742},
                   .open_qty = Qty{100},
                   .last = true},
        OrderRejected{.seq = SeqNum{2}, .operation = Operation::ApplyReduce, .id = OrderId{99},
                      .reason = ApplyReduceResult::UnknownOrderId, .last = true},
        OrderRejected{.seq = SeqNum{3}, .operation = Operation::ApplyReduce, .id = OrderId{1},
                      .reason = ApplyReduceResult::ZeroQuantity, .last = true},
    };
    EXPECT_EQ(recorder.events, expected);
    EXPECT_EQ(book.depth_at(Side::Buy, Price{18742}), Qty{100});
}

// The sentinels no_order_id and Side::None can never belong to a resting order, so
// every call that brings an order in refuses them. apply_add brings an id and a side.
TEST_F(EventBook, RejectedApplyAddWithNoOrderIdOrSideNone) {
    ASSERT_EQ(book.apply_add(no_order_id, Side::Buy, Price{18742}, Qty{100}, Timestamp{1ns}),
              ApplyAddResult::InvalidOrderId);
    ASSERT_EQ(book.apply_add(OrderId{5}, Side::None, Price{18742}, Qty{100}, Timestamp{2ns}),
              ApplyAddResult::InvalidSide);

    const std::vector<BookEvent> expected{
        OrderRejected{.seq = SeqNum{1}, .operation = Operation::ApplyAdd, .id = no_order_id,
                      .reason = ApplyAddResult::InvalidOrderId, .last = true},
        OrderRejected{.seq = SeqNum{2}, .operation = Operation::ApplyAdd, .id = OrderId{5},
                      .reason = ApplyAddResult::InvalidSide, .last = true},
    };
    EXPECT_EQ(recorder.events, expected);
    EXPECT_FALSE(book.best_bid().has_value());
    EXPECT_FALSE(book.find_order(OrderId{5}).has_value());
}

// apply_replace brings a new id (its side comes from the old order, so only the id is checked).
// The old order stays exactly as it was.
TEST_F(EventBook, RejectedApplyReplaceToNoOrderIdKeepsOldOrder) {
    ASSERT_EQ(book.apply_add(OrderId{1}, Side::Buy, Price{18742}, Qty{100}, Timestamp{1ns}),
              ApplyAddResult::Accepted);
    ASSERT_EQ(book.apply_replace(OrderId{1}, no_order_id, Price{18743}, Qty{10}, Timestamp{2ns}),
              ApplyReplaceResult::InvalidOrderId);

    const std::vector<BookEvent> expected{
        OrderAdded{.seq = SeqNum{1}, .id = OrderId{1}, .side = Side::Buy, .price = Price{18742},
                   .open_qty = Qty{100},
                   .last = true},
        OrderRejected{.seq = SeqNum{2}, .operation = Operation::ApplyReplace, .id = OrderId{1},
                      .reason = ApplyReplaceResult::InvalidOrderId, .last = true},
    };
    EXPECT_EQ(recorder.events, expected);
    EXPECT_EQ(book.find_order(OrderId{1}).value().price, Price{18742});
    EXPECT_EQ(book.depth_at(Side::Buy, Price{18742}), Qty{100});
    EXPECT_FALSE(book.check_invariants().has_value());
}

// For replace, the rejection names the old id (the call's first id), whichever id caused it.
TEST_F(EventBook, RejectedApplyReplaces) {
    ASSERT_EQ(book.apply_add(OrderId{1}, Side::Buy, Price{18742}, Qty{100}, Timestamp{1ns}),
              ApplyAddResult::Accepted);
    ASSERT_EQ(book.apply_add(OrderId{2}, Side::Buy, Price{18742}, Qty{200}, Timestamp{2ns}),
              ApplyAddResult::Accepted);
    ASSERT_EQ(book.apply_replace(OrderId{99}, OrderId{20}, Price{18743}, Qty{10}, Timestamp{3ns}),
              ApplyReplaceResult::UnknownOrderId);
    ASSERT_EQ(book.apply_replace(OrderId{1}, OrderId{2}, Price{18743}, Qty{10}, Timestamp{4ns}),
              ApplyReplaceResult::DuplicateOrderId);
    ASSERT_EQ(book.apply_replace(OrderId{1}, OrderId{20}, Price{18743}, Qty{0}, Timestamp{5ns}),
              ApplyReplaceResult::ZeroQuantity);

    const std::vector<BookEvent> expected{
        OrderAdded{.seq = SeqNum{1}, .id = OrderId{1}, .side = Side::Buy, .price = Price{18742},
                   .open_qty = Qty{100},
                   .last = true},
        OrderAdded{.seq = SeqNum{2}, .id = OrderId{2}, .side = Side::Buy, .price = Price{18742},
                   .open_qty = Qty{200},
                   .last = true},
        OrderRejected{.seq = SeqNum{3}, .operation = Operation::ApplyReplace, .id = OrderId{99},
                      .reason = ApplyReplaceResult::UnknownOrderId, .last = true},
        OrderRejected{.seq = SeqNum{4}, .operation = Operation::ApplyReplace, .id = OrderId{1},
                      .reason = ApplyReplaceResult::DuplicateOrderId, .last = true},
        OrderRejected{.seq = SeqNum{5}, .operation = Operation::ApplyReplace, .id = OrderId{1},
                      .reason = ApplyReplaceResult::ZeroQuantity, .last = true},
    };
    EXPECT_EQ(recorder.events, expected);
    EXPECT_EQ(book.depth_at(Side::Buy, Price{18742}), Qty{300});
    EXPECT_EQ(book.depth_at(Side::Buy, Price{18743}), Qty{0});
    EXPECT_FALSE(book.check_invariants().has_value());
}

// ---------- Queries, timing, and the callback rule ----------

TEST_F(EventBook, QueriesSendNothing) {
    ASSERT_EQ(book.apply_add(OrderId{1}, Side::Buy, Price{18742}, Qty{100}, Timestamp{1ns}),
              ApplyAddResult::Accepted);

    (void)book.find_order(OrderId{1});
    (void)book.find_order(OrderId{99});
    (void)book.queue_ahead(OrderId{1});
    (void)book.best_bid();
    (void)book.best_ask();
    (void)book.depth_at(Side::Buy, Price{18742});
    (void)book.check_invariants();

    EXPECT_EQ(recorder.events.size(), 1u);  // only the Added
}

namespace {
// Asks the book for the depth at the event's price from inside the callback.
class DepthProbe final : public OrderBookListener {
public:
    void on_added(const OrderAdded& e) noexcept override {
        depth_seen.push_back(book->depth_at(e.side, e.price));
    }
    void on_removed(const OrderRemoved& e) noexcept override {
        depth_seen.push_back(book->depth_at(e.side, e.price));
    }

    const OrderBook* book = nullptr;
    std::vector<Qty> depth_seen;
};
} // namespace

// Events arrive after the change is complete: the listener already sees the new depth.
// 100 after the first add, 300 after the second, 200 after cancelling the first.
TEST(EventTiming, ListenerSeesTheBookAfterTheChange) {
    DepthProbe probe;
    OrderBook book{probe};
    probe.book = &book;

    ASSERT_EQ(book.apply_add(OrderId{1}, Side::Buy, Price{18742}, Qty{100}, Timestamp{1ns}),
              ApplyAddResult::Accepted);
    ASSERT_EQ(book.apply_add(OrderId{2}, Side::Buy, Price{18742}, Qty{200}, Timestamp{2ns}),
              ApplyAddResult::Accepted);
    ASSERT_EQ(book.apply_cancel(OrderId{1}), ApplyCancelResult::Cancelled);

    const std::vector<Qty> expected{Qty{100}, Qty{300}, Qty{200}};
    EXPECT_EQ(probe.depth_seen, expected);
}

namespace {
// Breaks the rule on purpose: changes the book from inside a callback.
class CallsBackIn final : public OrderBookListener {
public:
    void on_added(const OrderAdded& e) noexcept override { (void)book->apply_cancel(e.id); }

    OrderBook* book = nullptr;
};
} // namespace

// Debug builds stop with the assert's message. Release builds (asserts off) only run the statement,
// which EXPECT_DEBUG_DEATH allows.
TEST(ListenerRules, CallingBackIntoTheBookIsCaughtInDebugBuilds) {
    CallsBackIn listener;
    OrderBook book{listener};
    listener.book = &book;

    EXPECT_DEBUG_DEATH(
        (void)book.apply_add(OrderId{1}, Side::Buy, Price{18742}, Qty{100}, Timestamp{1ns}),
        "Listener must not call back into the order book"
    );
}

// ---------- The stream is complete: a mirror built from events alone matches the book ----------
// Idea from R0141 (intrepidkarthi/orderbook, TestEventStreamReconstructsBook): if any event were
// missing or wrong, depth rebuilt from the events would drift from the book's own depth.

namespace {
// Rebuilds depth per (side, price) from events only, and counts calls whose last event arrived.
class MirrorListener final : public OrderBookListener {
public:
    void on_added(const OrderAdded& e) noexcept override {
        depth[{e.side, e.price.value()}] += e.open_qty.value();
        count_end(e.last);
    }
    void on_reduced(const OrderReduced& e) noexcept override {
        depth[{e.side, e.price.value()}] -= e.by.value();
        count_end(e.last);
    }
    void on_removed(const OrderRemoved& e) noexcept override {
        depth[{e.side, e.price.value()}] -= e.open_qty.value();
        count_end(e.last);
    }
    void on_rejected(const OrderRejected& e) noexcept override { count_end(e.last); }
    // A trade changes no depth: the maker's OrderReduced/OrderRemoved that follows it does.
    // It still counts for `last`, like every event.
    void on_trade(const Trade& e) noexcept override { count_end(e.last); }
    // Lifecycle events change no depth either; they count for `last` only.
    void on_accepted(const OrderAccepted& e) noexcept override { count_end(e.last); }
    void on_ended(const OrderEnded& e) noexcept override { count_end(e.last); }
    void on_modified(const OrderModified& e) noexcept override { count_end(e.last); }

    std::map<std::pair<Side, std::int64_t>, std::int64_t> depth;
    int calls_ended = 0;

private:
    void count_end(bool last) noexcept {
        if (last) ++calls_ended;
    }
};
} // namespace

namespace {
// The mirror's depth equals the book's at every price from 18738 to 18748 (every price these tests
// use), and exactly `calls` calls have ended. Each call sends at least one event, and its final
// event carries last = true.
void expect_mirror_matches(const OrderBook& book, const MirrorListener& mirror, int calls) {
    EXPECT_EQ(mirror.calls_ended, calls) << "after call " << calls;
    for (const Side side : {Side::Buy, Side::Sell}) {
        for (std::int64_t price = 18738; price <= 18748; ++price) {
            const auto it = mirror.depth.find({side, price});
            const std::int64_t mirrored = (it == mirror.depth.end()) ? 0 : it->second;
            EXPECT_EQ(book.depth_at(side, Price{price}).value(), mirrored)
                << "after call " << calls << ", side " << static_cast<int>(side)
                << ", price " << price;
        }
    }
}
} // namespace

// After every call: the mirror's depth equals the book's at every price used, and exactly one
// more call has ended.
TEST(EventStream, MirrorRebuiltFromEventsMatchesTheBookAfterEveryCall) {
    MirrorListener mirror;
    OrderBook book{mirror};
    int calls = 0;

    const auto check = [&] { expect_mirror_matches(book, mirror, ++calls); };

    ASSERT_EQ(book.apply_add(OrderId{1}, Side::Buy, Price{18742}, Qty{100}, Timestamp{1ns}),
              ApplyAddResult::Accepted);
    check();
    ASSERT_EQ(book.apply_add(OrderId{2}, Side::Buy, Price{18742}, Qty{200}, Timestamp{2ns}),
              ApplyAddResult::Accepted);
    check();
    ASSERT_EQ(book.apply_add(OrderId{10}, Side::Sell, Price{18745}, Qty{75}, Timestamp{3ns}),
              ApplyAddResult::Accepted);
    check();
    ASSERT_EQ(book.apply_modify(OrderId{1}, Price{18742}, Qty{60}, Timestamp{4ns}),
              ApplyModifyResult::Modified);
    check();  // down in place
    ASSERT_EQ(book.apply_modify(OrderId{2}, Price{18742}, Qty{250}, Timestamp{5ns}),
              ApplyModifyResult::Modified);
    check();  // up: loses place
    ASSERT_EQ(book.apply_modify(OrderId{10}, Price{18746}, Qty{75}, Timestamp{6ns}),
              ApplyModifyResult::Modified);
    check();  // new price
    ASSERT_EQ(book.apply_reduce(OrderId{1}, Qty{10}), ApplyReduceResult::Reduced);
    check();
    ASSERT_EQ(book.apply_replace(OrderId{2}, OrderId{20}, Price{18741}, Qty{120}, Timestamp{7ns}),
              ApplyReplaceResult::Replaced);
    check();
    ASSERT_EQ(book.apply_replace(OrderId{20}, OrderId{20}, Price{18743}, Qty{30}, Timestamp{8ns}),
              ApplyReplaceResult::Replaced);
    check();  // same id
    ASSERT_EQ(book.apply_add(OrderId{1}, Side::Sell, Price{18747}, Qty{5}, Timestamp{9ns}),
              ApplyAddResult::DuplicateOrderId);
    check();  // rejected: depth unchanged
    ASSERT_EQ(book.apply_reduce(OrderId{1}, Qty{500}), ApplyReduceResult::OverReduced);
    check();  // takes the whole order
    ASSERT_EQ(book.apply_cancel(OrderId{10}), ApplyCancelResult::Cancelled);
    check();
    ASSERT_EQ(book.apply_cancel(OrderId{10}), ApplyCancelResult::UnknownOrderId);
    check();  // rejected
}

// The same check through submit: trades, accepted and ended events change no depth, so
// the mirror must still match after every outcome. Book after each call, worked by hand:
//  3. asks 18745: 75 (id 10), 18746: 50 (id 11); bids 18742: 100 (id 1)
//  4. buy 40 @18743 does not reach 18745: rests        -> bids 18743: 40, 18742: 100
//  5. buy 30 @18745 takes 30 of id 10                  -> asks 18745: 45
//  6. buy 45 @18745 takes the last 45 of id 10         -> asks 18746: 50 only
//  7. buy 80 @18747 takes all 50 of id 11, rests 30    -> asks empty; bids 18747: 30 (id 5)
//  8. sell 10 @18744 takes 10 of id 5 (best bid 18747) -> bids 18747: 20
//  9. sell with zero quantity: rejected                -> unchanged
// 10. sell with id 1 (still resting): rejected         -> unchanged
// 11. sell 5 @18748 does not reach 18747: rests        -> asks 18748: 5
// 12. sell 20 @18747 takes the last 20 of id 5         -> bids 18743: 40, 18742: 100
TEST(EventStream, MirrorStaysExactThroughSubmits) {
    MirrorListener mirror;
    OrderBook book{mirror};
    int calls = 0;

    const auto check = [&] {
        expect_mirror_matches(book, mirror, ++calls);
        EXPECT_FALSE(book.is_crossed()) << "after call " << calls;
    };

    ASSERT_EQ(book.apply_add(OrderId{10}, Side::Sell, Price{18745}, Qty{75}, Timestamp{1ns}),
              ApplyAddResult::Accepted);
    check();
    ASSERT_EQ(book.apply_add(OrderId{11}, Side::Sell, Price{18746}, Qty{50}, Timestamp{2ns}),
              ApplyAddResult::Accepted);
    check();
    ASSERT_EQ(book.apply_add(OrderId{1}, Side::Buy, Price{18742}, Qty{100}, Timestamp{3ns}),
              ApplyAddResult::Accepted);
    check();
    ASSERT_EQ(book.submit_order({.id = OrderId{2}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{18743}, .total_qty = Qty{40},
                                 .arrival_time = Timestamp{4ns}}),
              SubmitResult::Rested);
    check();
    ASSERT_EQ(book.submit_order({.id = OrderId{3}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{18745}, .total_qty = Qty{30},
                                 .arrival_time = Timestamp{5ns}}),
              SubmitResult::Filled);
    check();
    ASSERT_EQ(book.submit_order({.id = OrderId{4}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{18745}, .total_qty = Qty{45},
                                 .arrival_time = Timestamp{6ns}}),
              SubmitResult::Filled);
    check();
    ASSERT_EQ(book.submit_order({.id = OrderId{5}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{18747}, .total_qty = Qty{80},
                                 .arrival_time = Timestamp{7ns}}),
              SubmitResult::PartiallyFilled);
    check();
    ASSERT_EQ(book.submit_order({.id = OrderId{6}, .owner = test_owner, .side = Side::Sell,
                                 .price = Price{18744}, .total_qty = Qty{10},
                                 .arrival_time = Timestamp{8ns}}),
              SubmitResult::Filled);
    check();
    ASSERT_EQ(book.submit_order({.id = OrderId{7}, .owner = test_owner, .side = Side::Sell,
                                 .price = Price{18740}, .total_qty = Qty{0},
                                 .arrival_time = Timestamp{9ns}}),
              SubmitResult::ZeroQuantity);
    check();
    ASSERT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Sell,
                                 .price = Price{18741}, .total_qty = Qty{5},
                                 .arrival_time = Timestamp{10ns}}),
              SubmitResult::DuplicateOrderId);
    check();
    ASSERT_EQ(book.submit_order({.id = OrderId{8}, .owner = test_owner, .side = Side::Sell,
                                 .price = Price{18748}, .total_qty = Qty{5},
                                 .arrival_time = Timestamp{11ns}}),
              SubmitResult::Rested);
    check();
    ASSERT_EQ(book.submit_order({.id = OrderId{9}, .owner = test_owner, .side = Side::Sell,
                                 .price = Price{18747}, .total_qty = Qty{20},
                                 .arrival_time = Timestamp{12ns}}),
              SubmitResult::Filled);
    check();
}

// The same check through the trader's modify: every outcome, including ones that trade and the
// one whose only event is OrderModified. Book after each call, worked by hand:
//  4. asks 18745: 75 (id 10), 18746: 50 (id 11); bids 18743: 40 (id 2), 18742: 100 (id 1)
//  5. 1 down to 60, same price: keeps priority          -> bids 18742: 60
//  6. 1 to the same terms again: unchanged              -> unchanged
//  7. 2 up to 90, same price: loses priority            -> bids 18743: 90
//  8. 2 to 18745: takes all 75 of id 10, rests 15       -> asks 18746: 50;
//                                                           bids 18745: 15, 18742: 60
//  9. 11 down to 18745: takes the 15 of id 2, rests 35  -> asks 18745: 35; bids 18742: 60
// 10. 11 to 18742, total 35 (15 traded, 20 open):
//     takes 20 of id 1                                  -> asks empty; bids 18742: 40
// 11. modify of an unknown id: rejected                 -> unchanged
// 12. modify of id 1 to zero quantity: rejected         -> unchanged
TEST(EventStream, MirrorStaysExactThroughModifies) {
    MirrorListener mirror;
    OrderBook book{mirror};
    int calls = 0;

    const auto check = [&] {
        expect_mirror_matches(book, mirror, ++calls);
        EXPECT_FALSE(book.is_crossed()) << "after call " << calls;
    };

    ASSERT_EQ(book.apply_add(OrderId{10}, Side::Sell, Price{18745}, Qty{75}, Timestamp{1ns}),
              ApplyAddResult::Accepted);
    check();
    ASSERT_EQ(book.apply_add(OrderId{11}, Side::Sell, Price{18746}, Qty{50}, Timestamp{2ns}),
              ApplyAddResult::Accepted);
    check();
    ASSERT_EQ(book.apply_add(OrderId{1}, Side::Buy, Price{18742}, Qty{100}, Timestamp{3ns}),
              ApplyAddResult::Accepted);
    check();
    ASSERT_EQ(book.apply_add(OrderId{2}, Side::Buy, Price{18743}, Qty{40}, Timestamp{4ns}),
              ApplyAddResult::Accepted);
    check();
    // The modifies below are a trader's: the four orders become test_owner's.
    for (const OrderId id : {OrderId{10}, OrderId{11}, OrderId{1}, OrderId{2}}) {
        test_utils::set_owner(book, id, test_owner);
    }
    ASSERT_EQ(book.modify_order({.id = OrderId{1}, .owner = test_owner, .price = Price{18742},
                                 .total_qty = Qty{60}, .arrival_time = Timestamp{5ns}}),
              ModifyResult::KeptPriority);
    check();
    ASSERT_EQ(book.modify_order({.id = OrderId{1}, .owner = test_owner, .price = Price{18742},
                                 .total_qty = Qty{60}, .arrival_time = Timestamp{6ns}}),
              ModifyResult::Unchanged);
    check();
    ASSERT_EQ(book.modify_order({.id = OrderId{2}, .owner = test_owner, .price = Price{18743},
                                 .total_qty = Qty{90}, .arrival_time = Timestamp{7ns}}),
              ModifyResult::LostPriority);
    check();
    ASSERT_EQ(book.modify_order({.id = OrderId{2}, .owner = test_owner, .price = Price{18745},
                                 .total_qty = Qty{90}, .arrival_time = Timestamp{8ns}}),
              ModifyResult::PartiallyFilled);
    check();
    ASSERT_EQ(book.modify_order({.id = OrderId{11}, .owner = test_owner, .price = Price{18745},
                                 .total_qty = Qty{50}, .arrival_time = Timestamp{9ns}}),
              ModifyResult::PartiallyFilled);
    check();
    ASSERT_EQ(book.modify_order({.id = OrderId{11}, .owner = test_owner, .price = Price{18742},
                                 .total_qty = Qty{35}, .arrival_time = Timestamp{10ns}}),
              ModifyResult::Filled);
    check();
    ASSERT_EQ(book.modify_order({.id = OrderId{99}, .owner = test_owner, .price = Price{18742},
                                 .total_qty = Qty{10}, .arrival_time = Timestamp{11ns}}),
              ModifyResult::UnknownOrderId);
    check();
    ASSERT_EQ(book.modify_order({.id = OrderId{1}, .owner = test_owner, .price = Price{18742},
                                 .total_qty = Qty{0}, .arrival_time = Timestamp{12ns}}),
              ModifyResult::ZeroQuantity);
    check();
}

// ---------- The trade event ----------
// These check the event itself; trades sent by the book are tested in submit and sweep tests.

// Two trades are equal only when every field is equal; one differing field makes them unequal.
TEST(TradeEvent, ComparesEveryField) {
    const Trade trade{.seq = SeqNum{2}, .trade_id = TradeId{1}, .maker_id = OrderId{10},
                      .taker_id = OrderId{11}, .price = Price{18745}, .qty = Qty{20},
                      .aggressor = Side::Buy, .last = false};

    Trade same = trade;
    EXPECT_EQ(same, trade);

    Trade other_trade_id = trade;
    other_trade_id.trade_id = TradeId{2};
    EXPECT_NE(other_trade_id, trade);

    Trade other_maker = trade;
    other_maker.maker_id = OrderId{12};
    EXPECT_NE(other_maker, trade);

    Trade other_qty = trade;
    other_qty.qty = Qty{21};
    EXPECT_NE(other_qty, trade);

    Trade other_aggressor = trade;
    other_aggressor.aggressor = Side::Sell;
    EXPECT_NE(other_aggressor, trade);
}

// The listener rules still hold with five event types and the new reason
// field: events can be copied as raw bytes into a queue, and one BookEvent fits a 64-byte cache
// line.
static_assert(std::is_trivially_copyable_v<Trade>, "Trade must be copyable as raw bytes");
static_assert(std::is_trivially_copyable_v<OrderReduced>,
              "OrderReduced must stay copyable as raw bytes");
static_assert(std::is_trivially_copyable_v<BookEvent>, "BookEvent must be copyable as raw bytes");
static_assert(sizeof(BookEvent) <= 64, "one BookEvent must fit in a 64-byte cache line");
// BookEvent is as large as its largest event plus its type tag, so Trade (with
// trade_id and taker_id) must stay at 56 bytes or less for BookEvent to keep fitting.
static_assert(sizeof(Trade) <= 56, "Trade must leave room for BookEvent's type tag");
// OrderAccepted echoes the request, expire date included, and must also stay within 56 bytes.
static_assert(sizeof(OrderAccepted) <= 56,
              "OrderAccepted must leave room for BookEvent's type tag");

// The default listener accepts a trade and does nothing (a book with no listener must not care).
TEST(TradeEvent, DefaultListenerIgnoresTrades) {
    NullListener listener;
    OrderBookListener& base = listener;
    base.on_trade(Trade{.seq = SeqNum{1}, .trade_id = TradeId{1}, .maker_id = OrderId{10},
                        .taker_id = OrderId{11}, .price = Price{18742}, .qty = Qty{5},
                        .aggressor = Side::Sell, .last = true});
    SUCCEED();
}

// ---------- Lifecycle events ----------

// Same rules for the three lifecycle events: copyable as raw bytes. (The size check on BookEvent
// above now covers all eight event types.)
static_assert(std::is_trivially_copyable_v<OrderAccepted>,
              "OrderAccepted must be copyable as raw bytes");
static_assert(std::is_trivially_copyable_v<OrderEnded>, "OrderEnded must be copyable as raw bytes");
static_assert(std::is_trivially_copyable_v<OrderModified>,
              "OrderModified must be copyable as raw bytes");

// The default listener accepts all three lifecycle events and does nothing.
TEST(LifecycleEvents, DefaultListenerIgnoresThem) {
    NullListener listener;
    OrderBookListener& base = listener;
    base.on_accepted(OrderAccepted{.seq = SeqNum{1}, .id = OrderId{1}, .price = Price{18745},
                                   .total_qty = Qty{75}, .arrival_time = Timestamp{1ns},
                                   .side = Side::Buy, .last = false});
    base.on_ended(OrderEnded{.seq = SeqNum{2}, .id = OrderId{1}, .unfilled_qty = Qty{0},
                             .reason = EndReason::Filled, .last = true});
    base.on_modified(OrderModified{.seq = SeqNum{3}, .id = OrderId{2}, .price = Price{18746},
                                   .open_qty = Qty{50}, .arrival_time = Timestamp{2ns},
                                   .side = Side::Sell, .last = true});
    SUCCEED();
}

// ---------- The trader's cancel ----------
// cancel_order and apply_cancel behave the same today; these pin that they remove the same way and
// that a refusal names the call the trader made.

TEST_F(EventBook, CancelOrderSendsTheSameEventsAsApplyCancel) {
    RecordingListener feed_recorder;
    OrderBook feed_book{feed_recorder};
    ASSERT_EQ(book.apply_add(OrderId{1}, Side::Sell, Price{18745}, Qty{40}, Timestamp{1ns}),
              ApplyAddResult::Accepted);
    ASSERT_EQ(feed_book.apply_add(OrderId{1}, Side::Sell, Price{18745}, Qty{40}, Timestamp{1ns}),
              ApplyAddResult::Accepted);
    // The trader's order; feed_book's #1 has no owner.
    test_utils::set_owner(book, OrderId{1}, test_owner);

    ASSERT_EQ(book.cancel_order({.id = OrderId{1}, .owner = test_owner}), CancelResult::Cancelled);
    ASSERT_EQ(feed_book.apply_cancel(OrderId{1}), ApplyCancelResult::Cancelled);

    const std::vector<BookEvent> expected{
        OrderAdded{.seq = SeqNum{1}, .id = OrderId{1}, .side = Side::Sell, .price = Price{18745},
                   .open_qty = Qty{40}, .last = true},
        OrderRemoved{.seq = SeqNum{2}, .id = OrderId{1}, .side = Side::Sell,
                     .price = Price{18745}, .open_qty = Qty{40}, .reason = RemoveReason::Cancelled,
                     .last = true},
    };
    EXPECT_EQ(recorder.events, expected);
    EXPECT_EQ(feed_recorder.events, expected);
    EXPECT_FALSE(book.best_ask().has_value());
}

TEST_F(EventBook, RejectedCancelOrderNamesTheTraderCall) {
    ASSERT_EQ(book.cancel_order({.id = OrderId{99}, .owner = test_owner}),
              CancelResult::UnknownOrderId);

    const std::vector<BookEvent> expected{
        OrderRejected{.seq = SeqNum{1}, .operation = Operation::Cancel, .id = OrderId{99},
                      .reason = CancelResult::UnknownOrderId, .last = true},
    };
    EXPECT_EQ(recorder.events, expected);
}

// The trader's usual case: a submit trades part, rests the rest, then the trader pulls the rest.
TEST_F(EventBook, CancelOrderRemovesWhatASubmitLeftResting) {
    ASSERT_EQ(book.apply_add(OrderId{1}, Side::Sell, Price{18745}, Qty{30}, Timestamp{1ns}),
              ApplyAddResult::Accepted);
    ASSERT_EQ(book.submit_order({.id = OrderId{2}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{18745}, .total_qty = Qty{100},
                                 .arrival_time = Timestamp{2ns}}),
              SubmitResult::PartiallyFilled);
    recorder.events.clear();

    ASSERT_EQ(book.cancel_order({.id = OrderId{2}, .owner = test_owner}), CancelResult::Cancelled);

    const std::vector<BookEvent> expected{
        OrderRemoved{.seq = SeqNum{6}, .id = OrderId{2}, .side = Side::Buy, .price = Price{18745},
                     .open_qty = Qty{70}, .reason = RemoveReason::Cancelled, .last = true},
    };
    EXPECT_EQ(recorder.events, expected);
    EXPECT_FALSE(book.best_bid().has_value());
    EXPECT_FALSE(book.best_ask().has_value());
}
