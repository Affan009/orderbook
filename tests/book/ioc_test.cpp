// submit_order with time in force IOC (immediate or cancel): trade what is possible right now,
// cancel the rest. An IOC order never rests.
//
// Every expected event list below is worked by hand from these rules:
// - an IOC trades exactly as a plain limit order does: best price first, oldest first within a
//   level, never beyond its limit;
// - whatever is left is cancelled: the final event is OrderEnded with the quantity left and the
//   reason NoLiquidity, the result is Cancelled, and there is no OrderAdded;
// - an IOC that fills completely ends as any other taker: OrderEnded with 0 left, reason Filled;
// - OrderAccepted carries the time in force, so a listener knows which kind of order it was.

#include <chrono>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "orderbook/book/order_book.hpp"
#include "test_utils.hpp"

using namespace std::chrono_literals;
using namespace orderbook::core;
using orderbook::book::EndReason;
using orderbook::book::OrderAccepted;
using orderbook::book::OrderAdded;
using orderbook::book::OrderEnded;
using orderbook::book::OrderRemoved;
using orderbook::book::RemoveReason;
using orderbook::book::SubmitResult;
using orderbook::book::TimeInForce;
using orderbook::book::Trade;

using ::testing::ElementsAre;
using test_utils::test_owner;

class IocBook : public test_utils::MatchingBook {};

// ---------- Part of it trades ----------

// 60 are offered at the limit and 100 are wanted: 60 trade and the other 40 are cancelled.
// A plain limit order would leave those 40 resting as the new best bid.
TEST_F(IocBook, BuyTradesWhatIsThereAndTheRestIsCancelled) {
    rest(OrderId{10}, Side::Sell, Price{18745}, Qty{60}, Timestamp{1ns});

    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{18745}, .total_qty = Qty{100},
                                 .arrival_time = Timestamp{2ns},
                                 .time_in_force = TimeInForce::IOC}),
              SubmitResult::Cancelled);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderAccepted{.seq = SeqNum{2}, .id = OrderId{1}, .price = Price{18745},
                      .total_qty = Qty{100}, .arrival_time = Timestamp{2ns}, .side = Side::Buy,
                      .time_in_force = TimeInForce::IOC, .last = false},
        Trade{.seq = SeqNum{3}, .trade_id = TradeId{1}, .maker_id = OrderId{10},
              .taker_id = OrderId{1}, .price = Price{18745}, .qty = Qty{60},
              .aggressor = Side::Buy, .last = false},
        OrderRemoved{.seq = SeqNum{4}, .id = OrderId{10}, .side = Side::Sell,
                     .price = Price{18745}, .open_qty = Qty{60}, .reason = RemoveReason::Filled,
                     .last = false},
        OrderEnded{.seq = SeqNum{5}, .id = OrderId{1}, .unfilled_qty = Qty{40},
                   .reason = EndReason::NoLiquidity, .last = true}
    ));
    EXPECT_FALSE(book.best_bid().has_value());
    EXPECT_FALSE(book.find_order(OrderId{1}).has_value());
    expect_sound_book();
}

// Mirror, over two levels: a sell for 100 limited to 18740 takes 40 @ 18742 and 30 @ 18740.
// The 80 bid at 18735 are beyond its limit, so they stay and the last 30 are cancelled.
TEST_F(IocBook, SellStopsAtItsLimitAndTheRestIsCancelled) {
    rest(OrderId{10}, Side::Buy, Price{18742}, Qty{40}, Timestamp{1ns});
    rest(OrderId{11}, Side::Buy, Price{18740}, Qty{30}, Timestamp{2ns});
    rest(OrderId{12}, Side::Buy, Price{18735}, Qty{80}, Timestamp{3ns});

    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Sell,
                                 .price = Price{18740}, .total_qty = Qty{100},
                                 .arrival_time = Timestamp{4ns},
                                 .time_in_force = TimeInForce::IOC}),
              SubmitResult::Cancelled);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderAccepted{.seq = SeqNum{4}, .id = OrderId{1}, .price = Price{18740},
                      .total_qty = Qty{100}, .arrival_time = Timestamp{4ns}, .side = Side::Sell,
                      .time_in_force = TimeInForce::IOC, .last = false},
        Trade{.seq = SeqNum{5}, .trade_id = TradeId{1}, .maker_id = OrderId{10},
              .taker_id = OrderId{1}, .price = Price{18742}, .qty = Qty{40},
              .aggressor = Side::Sell, .last = false},
        OrderRemoved{.seq = SeqNum{6}, .id = OrderId{10}, .side = Side::Buy,
                     .price = Price{18742}, .open_qty = Qty{40}, .reason = RemoveReason::Filled,
                     .last = false},
        Trade{.seq = SeqNum{7}, .trade_id = TradeId{2}, .maker_id = OrderId{11},
              .taker_id = OrderId{1}, .price = Price{18740}, .qty = Qty{30},
              .aggressor = Side::Sell, .last = false},
        OrderRemoved{.seq = SeqNum{8}, .id = OrderId{11}, .side = Side::Buy,
                     .price = Price{18740}, .open_qty = Qty{30}, .reason = RemoveReason::Filled,
                     .last = false},
        OrderEnded{.seq = SeqNum{9}, .id = OrderId{1}, .unfilled_qty = Qty{30},
                   .reason = EndReason::NoLiquidity, .last = true}
    ));
    EXPECT_EQ(book.best_bid(), Price{18735});
    EXPECT_EQ(book.depth_at(Side::Buy, Price{18735}), Qty{80});
    EXPECT_FALSE(book.best_ask().has_value());
    expect_sound_book();
}

// ---------- None of it trades ----------

// The other side is empty: the whole order is cancelled. It was valid, so it is accepted and then
// ended, never rejected.
TEST_F(IocBook, IntoAnEmptyBookIsCancelledWhole) {
    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{18745}, .total_qty = Qty{100},
                                 .arrival_time = Timestamp{1ns},
                                 .time_in_force = TimeInForce::IOC}),
              SubmitResult::Cancelled);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderAccepted{.seq = SeqNum{1}, .id = OrderId{1}, .price = Price{18745},
                      .total_qty = Qty{100}, .arrival_time = Timestamp{1ns}, .side = Side::Buy,
                      .time_in_force = TimeInForce::IOC, .last = false},
        OrderEnded{.seq = SeqNum{2}, .id = OrderId{1}, .unfilled_qty = Qty{100},
                   .reason = EndReason::NoLiquidity, .last = true}
    ));
    EXPECT_FALSE(book.best_bid().has_value());
    expect_sound_book();
}

// There is an offer, but above the limit (18745 against 18744): same ending, and the ask is
// untouched.
TEST_F(IocBook, BuyBelowTheAskIsCancelledWhole) {
    rest(OrderId{10}, Side::Sell, Price{18745}, Qty{60}, Timestamp{1ns});

    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{18744}, .total_qty = Qty{100},
                                 .arrival_time = Timestamp{2ns},
                                 .time_in_force = TimeInForce::IOC}),
              SubmitResult::Cancelled);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderAccepted{.seq = SeqNum{2}, .id = OrderId{1}, .price = Price{18744},
                      .total_qty = Qty{100}, .arrival_time = Timestamp{2ns}, .side = Side::Buy,
                      .time_in_force = TimeInForce::IOC, .last = false},
        OrderEnded{.seq = SeqNum{3}, .id = OrderId{1}, .unfilled_qty = Qty{100},
                   .reason = EndReason::NoLiquidity, .last = true}
    ));
    EXPECT_FALSE(book.best_bid().has_value());
    EXPECT_EQ(book.depth_at(Side::Sell, Price{18745}), Qty{60});
    expect_sound_book();
}

// ---------- All of it trades ----------

// Exactly enough is offered: nothing is left to cancel, so the order ends as Filled.
TEST_F(IocBook, AFullFillEndsAsFilled) {
    rest(OrderId{10}, Side::Sell, Price{18745}, Qty{100}, Timestamp{1ns});

    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{18745}, .total_qty = Qty{100},
                                 .arrival_time = Timestamp{2ns},
                                 .time_in_force = TimeInForce::IOC}),
              SubmitResult::Filled);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderAccepted{.seq = SeqNum{2}, .id = OrderId{1}, .price = Price{18745},
                      .total_qty = Qty{100}, .arrival_time = Timestamp{2ns}, .side = Side::Buy,
                      .time_in_force = TimeInForce::IOC, .last = false},
        Trade{.seq = SeqNum{3}, .trade_id = TradeId{1}, .maker_id = OrderId{10},
              .taker_id = OrderId{1}, .price = Price{18745}, .qty = Qty{100},
              .aggressor = Side::Buy, .last = false},
        OrderRemoved{.seq = SeqNum{4}, .id = OrderId{10}, .side = Side::Sell,
                     .price = Price{18745}, .open_qty = Qty{100}, .reason = RemoveReason::Filled,
                     .last = false},
        OrderEnded{.seq = SeqNum{5}, .id = OrderId{1}, .unfilled_qty = Qty{0},
                   .reason = EndReason::Filled, .last = true}
    ));
    expect_sound_book();
}

// ---------- Around it ----------

// A cancelled IOC leaves nothing behind, so its id is free: the same id is not a duplicate.
TEST_F(IocBook, TheIdIsFreeAfterACancelledIoc) {
    ASSERT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{18745}, .total_qty = Qty{100},
                                 .arrival_time = Timestamp{1ns},
                                 .time_in_force = TimeInForce::IOC}),
              SubmitResult::Cancelled);

    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{18745}, .total_qty = Qty{100},
                                 .arrival_time = Timestamp{2ns}}),
              SubmitResult::Rested);
    expect_sound_book();
}

// A request that names no time in force is GFD (good for day), as FIX and the venues default
// (decision 0027): it rests, and OrderAccepted says GFD.
TEST_F(IocBook, ARequestWithoutATimeInForceIsGfdAndRests) {
    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{18745}, .total_qty = Qty{100},
                                 .arrival_time = Timestamp{1ns}}),
              SubmitResult::Rested);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderAccepted{.seq = SeqNum{1}, .id = OrderId{1}, .price = Price{18745},
                      .total_qty = Qty{100}, .arrival_time = Timestamp{1ns}, .side = Side::Buy,
                      .time_in_force = TimeInForce::GFD, .last = false},
        OrderAdded{.seq = SeqNum{2}, .id = OrderId{1}, .side = Side::Buy, .price = Price{18745},
                   .open_qty = Qty{100}, .last = true}
    ));
    expect_sound_book();
}
