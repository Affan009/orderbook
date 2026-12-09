// apply_execute, the feed call for "order X traded N shares" (ITCH E and C).
// The book copies what the feed reports and never matches by itself.
//
// Every expected event list below is worked by hand from these rules:
// - a printable execution sends a Trade, then the resting order's change: OrderReduced (reason
//   Filled) if some is left, OrderRemoved (reason Filled) if not; only that second event has
//   last = true. Non-printable: the book change alone.
// - the Trade copies the feed's trade id; the taker is unknown (no_order_id); the aggressor is the
//   side opposite the resting order; the price is the feed's price if given (C), else the order's.
// - an execution takes at most what rests; if the feed claims more, the result says Overfilled.
// - sequence numbers run on from the setup orders with no gap.

#include <chrono>
#include <optional>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "orderbook/book/order_book.hpp"
#include "test_utils.hpp"

using namespace std::chrono_literals;
using namespace orderbook::core;
using orderbook::book::ApplyExecuteResult;
using orderbook::book::Operation;
using orderbook::book::OrderReduced;
using orderbook::book::OrderRejected;
using orderbook::book::OrderRemoved;
using orderbook::book::ReduceReason;
using orderbook::book::RemoveReason;
using orderbook::book::Trade;

// Named one by one rather than `using namespace ::testing` (see submit_test.cpp).
using ::testing::ElementsAre;

// ---------- Shared setup ----------
class ExecuteBook : public test_utils::MatchingBook {};

// ---------- ITCH E: executed at the order's own price ----------

// Asks 7 (100 @18750, first) and 8 (50 @18750). The feed says 7 traded 30. Someone bought, so the
// aggressor is Buy; who bought is not in the message. 7 keeps 70 and stays in front of 8.
TEST_F(ExecuteBook, PartialExecutionReducesTheOrderAndKeepsItsPlace) {
    rest(OrderId{7}, Side::Sell, Price{18750}, Qty{100}, Timestamp{1ns});
    rest(OrderId{8}, Side::Sell, Price{18750}, Qty{50}, Timestamp{2ns});

    EXPECT_EQ(book.apply_execute(OrderId{7}, Qty{30}, TradeId{501}, std::nullopt, true),
              ApplyExecuteResult::PartiallyFilled);

    EXPECT_THAT(recorder.events, ElementsAre(
        Trade{.seq = SeqNum{3}, .trade_id = TradeId{501}, .maker_id = OrderId{7},
              .taker_id = no_order_id, .price = Price{18750}, .qty = Qty{30},
              .aggressor = Side::Buy, .last = false},
        OrderReduced{.seq = SeqNum{4}, .id = OrderId{7}, .side = Side::Sell, .price = Price{18750},
                     .open_qty = Qty{70}, .by = Qty{30},
                     .reason = ReduceReason::Filled, .last = true}
    ));
    EXPECT_EQ(book.queue_ahead(OrderId{7}), Qty{0});
    EXPECT_EQ(book.queue_ahead(OrderId{8}), Qty{70});
    EXPECT_EQ(book.depth_at(Side::Sell, Price{18750}), Qty{120});
    expect_sound_book();
}

// Mirror on the bid side: the whole order trades, so it leaves the book; the aggressor was a
// seller.
TEST_F(ExecuteBook, ExecutionOfTheWholeOrderRemovesIt) {
    rest(OrderId{7}, Side::Buy, Price{18740}, Qty{100}, Timestamp{1ns});

    EXPECT_EQ(book.apply_execute(OrderId{7}, Qty{100}, TradeId{502}, std::nullopt, true),
              ApplyExecuteResult::Filled);

    EXPECT_THAT(recorder.events, ElementsAre(
        Trade{.seq = SeqNum{2}, .trade_id = TradeId{502}, .maker_id = OrderId{7},
              .taker_id = no_order_id, .price = Price{18740}, .qty = Qty{100},
              .aggressor = Side::Sell, .last = false},
        OrderRemoved{.seq = SeqNum{3}, .id = OrderId{7}, .side = Side::Buy, .price = Price{18740},
                     .open_qty = Qty{100}, .reason = RemoveReason::Filled, .last = true}
    ));
    EXPECT_EQ(book.best_bid(), std::nullopt);
    EXPECT_FALSE(book.find_order(OrderId{7}).has_value());
    expect_sound_book();
}

// ITCH executions are cumulative: 30, then 70, use up an order of 100. Each one is its own trade.
TEST_F(ExecuteBook, ExecutionsAddUp) {
    rest(OrderId{7}, Side::Sell, Price{18750}, Qty{100}, Timestamp{1ns});

    EXPECT_EQ(book.apply_execute(OrderId{7}, Qty{30}, TradeId{501}, std::nullopt, true),
              ApplyExecuteResult::PartiallyFilled);
    EXPECT_EQ(book.apply_execute(OrderId{7}, Qty{70}, TradeId{502}, std::nullopt, true),
              ApplyExecuteResult::Filled);

    EXPECT_THAT(recorder.events, ElementsAre(
        Trade{.seq = SeqNum{2}, .trade_id = TradeId{501}, .maker_id = OrderId{7},
              .taker_id = no_order_id, .price = Price{18750}, .qty = Qty{30},
              .aggressor = Side::Buy, .last = false},
        OrderReduced{.seq = SeqNum{3}, .id = OrderId{7}, .side = Side::Sell, .price = Price{18750},
                     .open_qty = Qty{70}, .by = Qty{30},
                     .reason = ReduceReason::Filled, .last = true},
        Trade{.seq = SeqNum{4}, .trade_id = TradeId{502}, .maker_id = OrderId{7},
              .taker_id = no_order_id, .price = Price{18750}, .qty = Qty{70},
              .aggressor = Side::Buy, .last = false},
        OrderRemoved{.seq = SeqNum{5}, .id = OrderId{7}, .side = Side::Sell, .price = Price{18750},
                     .open_qty = Qty{70}, .reason = RemoveReason::Filled, .last = true}
    ));
    EXPECT_EQ(book.best_ask(), std::nullopt);
    expect_sound_book();
}

// ---------- ITCH C: executed at a price the feed gives ----------

// The trade happened at 18748, not at the order's 18750 (for example in an auction). The Trade
// reports 18748; the order itself stays at its own price in the book.
TEST_F(ExecuteBook, ExecutionWithAPriceTradesAtThatPrice) {
    rest(OrderId{7}, Side::Sell, Price{18750}, Qty{100}, Timestamp{1ns});

    EXPECT_EQ(book.apply_execute(OrderId{7}, Qty{30}, TradeId{501}, Price{18748}, true),
              ApplyExecuteResult::PartiallyFilled);

    EXPECT_THAT(recorder.events, ElementsAre(
        Trade{.seq = SeqNum{2}, .trade_id = TradeId{501}, .maker_id = OrderId{7},
              .taker_id = no_order_id, .price = Price{18748}, .qty = Qty{30},
              .aggressor = Side::Buy, .last = false},
        OrderReduced{.seq = SeqNum{3}, .id = OrderId{7}, .side = Side::Sell, .price = Price{18750},
                     .open_qty = Qty{70}, .by = Qty{30},
                     .reason = ReduceReason::Filled, .last = true}
    ));
    EXPECT_EQ(book.depth_at(Side::Sell, Price{18750}), Qty{70});
    expect_sound_book();
}

// Non-printable: these shares are counted later in one summary print (ITCH Q), so this execution
// sends no Trade. The book still changes, and the reason Filled still says it was a fill.
TEST_F(ExecuteBook, NonPrintableExecutionChangesTheBookButSendsNoTrade) {
    rest(OrderId{7}, Side::Sell, Price{18750}, Qty{100}, Timestamp{1ns});

    EXPECT_EQ(book.apply_execute(OrderId{7}, Qty{30}, TradeId{501}, Price{18748}, false),
              ApplyExecuteResult::PartiallyFilled);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderReduced{.seq = SeqNum{2}, .id = OrderId{7}, .side = Side::Sell, .price = Price{18750},
                     .open_qty = Qty{70}, .by = Qty{30},
                     .reason = ReduceReason::Filled, .last = true}
    ));
    EXPECT_EQ(book.depth_at(Side::Sell, Price{18750}), Qty{70});
    expect_sound_book();
}

// ---------- The feed claims more than rests ----------

// 130 reported against 100 resting: the book takes all 100 (the venue says the order is done),
// reports what really traded (100, not 130), and the result tells the caller the feed overstated.
TEST_F(ExecuteBook, OverstatedExecutionTakesWhatRestsAndSaysSo) {
    rest(OrderId{7}, Side::Sell, Price{18750}, Qty{100}, Timestamp{1ns});

    EXPECT_EQ(book.apply_execute(OrderId{7}, Qty{130}, TradeId{501}, std::nullopt, true),
              ApplyExecuteResult::Overfilled);

    EXPECT_THAT(recorder.events, ElementsAre(
        Trade{.seq = SeqNum{2}, .trade_id = TradeId{501}, .maker_id = OrderId{7},
              .taker_id = no_order_id, .price = Price{18750}, .qty = Qty{100},
              .aggressor = Side::Buy, .last = false},
        OrderRemoved{.seq = SeqNum{3}, .id = OrderId{7}, .side = Side::Sell, .price = Price{18750},
                     .open_qty = Qty{100}, .reason = RemoveReason::Filled, .last = true}
    ));
    EXPECT_EQ(book.best_ask(), std::nullopt);
    expect_sound_book();
}

// ---------- Refused before any change ----------

// An id that is not resting is refused. That includes no_order_id: it can never rest, so the
// ordinary "unknown" answer already covers it; no extra check is needed.
TEST_F(ExecuteBook, UnknownIdIsRejectedAndChangesNothing) {
    rest(OrderId{7}, Side::Sell, Price{18750}, Qty{100}, Timestamp{1ns});

    EXPECT_EQ(book.apply_execute(OrderId{99}, Qty{30}, TradeId{501}, std::nullopt, true),
              ApplyExecuteResult::UnknownOrderId);
    EXPECT_EQ(book.apply_execute(no_order_id, Qty{30}, TradeId{502}, std::nullopt, true),
              ApplyExecuteResult::UnknownOrderId);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderRejected{.seq = SeqNum{2}, .operation = Operation::ApplyExecute, .id = OrderId{99},
                      .reason = ApplyExecuteResult::UnknownOrderId, .last = true},
        OrderRejected{.seq = SeqNum{3}, .operation = Operation::ApplyExecute, .id = no_order_id,
                      .reason = ApplyExecuteResult::UnknownOrderId, .last = true}
    ));
    EXPECT_EQ(book.depth_at(Side::Sell, Price{18750}), Qty{100});
    expect_sound_book();
}

TEST_F(ExecuteBook, ZeroQuantityIsRejectedAndChangesNothing) {
    rest(OrderId{7}, Side::Sell, Price{18750}, Qty{100}, Timestamp{1ns});

    EXPECT_EQ(book.apply_execute(OrderId{7}, Qty{0}, TradeId{501}, std::nullopt, true),
              ApplyExecuteResult::ZeroQuantity);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderRejected{.seq = SeqNum{2}, .operation = Operation::ApplyExecute, .id = OrderId{7},
                      .reason = ApplyExecuteResult::ZeroQuantity, .last = true}
    ));
    EXPECT_EQ(book.depth_at(Side::Sell, Price{18750}), Qty{100});
    expect_sound_book();
}
