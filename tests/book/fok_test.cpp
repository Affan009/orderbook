// submit_order with time in force FOK (fill or kill): trade the whole quantity right now, or
// trade nothing at all. A FOK order never rests.
//
// Every expected event list below is worked by hand from these rules:
// - before any trade, the quantity on the other side is added up at prices the order accepts. If it
//   reaches the order's quantity, the order trades exactly as a plain limit order would;
// - if it does not, nothing trades and no resting order changes: OrderAccepted, then OrderEnded
//   with the whole quantity unfilled and the reason InsufficientQty; the result is Cancelled;
// - the order was valid, so it is accepted and then ended, never rejected.

#include <chrono>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "orderbook/book/order_book.hpp"
#include "test_utils.hpp"

using namespace std::chrono_literals;
using namespace orderbook::core;
using orderbook::book::EndReason;
using orderbook::book::OrderAccepted;
using orderbook::book::OrderEnded;
using orderbook::book::OrderReduced;
using orderbook::book::OrderRemoved;
using orderbook::book::ReduceReason;
using orderbook::book::RemoveReason;
using orderbook::book::SubmitResult;
using orderbook::book::TimeInForce;
using orderbook::book::Trade;

using ::testing::_;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::Field;
using ::testing::VariantWith;
using test_utils::test_owner;

class FokBook : public test_utils::MatchingBook {
protected:
    // The asks most tests start from: 60 @ 18745, 30 @ 18750, 50 @ 18760 (sequence numbers 1 to 3).
    void rest_three_asks() {
        rest(OrderId{10}, Side::Sell, Price{18745}, Qty{60}, Timestamp{1ns});
        rest(OrderId{11}, Side::Sell, Price{18750}, Qty{30}, Timestamp{2ns});
        rest(OrderId{12}, Side::Sell, Price{18760}, Qty{50}, Timestamp{3ns});
    }
};

// ---------- Killed: not enough within the limit ----------

// Within 18750 there are 60 + 30 = 90, and 100 are wanted. The 50 at 18760 would be enough but are
// beyond the limit, so they do not count. Nothing trades and all three asks stay as they were.
TEST_F(FokBook, BuyIsKilledWhenTheLimitLeavesTooLittle) {
    rest_three_asks();

    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{18750}, .total_qty = Qty{100},
                                 .arrival_time = Timestamp{4ns},
                                 .time_in_force = TimeInForce::FOK}),
              SubmitResult::Cancelled);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderAccepted{.seq = SeqNum{4}, .id = OrderId{1}, .price = Price{18750},
                      .total_qty = Qty{100}, .arrival_time = Timestamp{4ns}, .side = Side::Buy,
                      .time_in_force = TimeInForce::FOK, .last = false},
        OrderEnded{.seq = SeqNum{5}, .id = OrderId{1}, .unfilled_qty = Qty{100},
                   .reason = EndReason::InsufficientQty, .last = true}
    ));
    EXPECT_EQ(book.depth_at(Side::Sell, Price{18745}), Qty{60});
    EXPECT_EQ(book.depth_at(Side::Sell, Price{18750}), Qty{30});
    EXPECT_EQ(book.depth_at(Side::Sell, Price{18760}), Qty{50});
    EXPECT_FALSE(book.best_bid().has_value());
    expect_sound_book();
}

// Mirror, one short: the bids within 18740 hold 40 + 30 = 70 and 71 are offered. The 80 bid at
// 18735 are below the seller's limit.
TEST_F(FokBook, SellIsKilledWhenOneShort) {
    rest(OrderId{10}, Side::Buy, Price{18742}, Qty{40}, Timestamp{1ns});
    rest(OrderId{11}, Side::Buy, Price{18740}, Qty{30}, Timestamp{2ns});
    rest(OrderId{12}, Side::Buy, Price{18735}, Qty{80}, Timestamp{3ns});

    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Sell,
                                 .price = Price{18740}, .total_qty = Qty{71},
                                 .arrival_time = Timestamp{4ns},
                                 .time_in_force = TimeInForce::FOK}),
              SubmitResult::Cancelled);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderAccepted{.seq = SeqNum{4}, .id = OrderId{1}, .price = Price{18740},
                      .total_qty = Qty{71}, .arrival_time = Timestamp{4ns}, .side = Side::Sell,
                      .time_in_force = TimeInForce::FOK, .last = false},
        OrderEnded{.seq = SeqNum{5}, .id = OrderId{1}, .unfilled_qty = Qty{71},
                   .reason = EndReason::InsufficientQty, .last = true}
    ));
    EXPECT_EQ(book.depth_at(Side::Buy, Price{18742}), Qty{40});
    EXPECT_EQ(book.depth_at(Side::Buy, Price{18740}), Qty{30});
    EXPECT_EQ(book.depth_at(Side::Buy, Price{18735}), Qty{80});
    EXPECT_FALSE(book.best_ask().has_value());
    expect_sound_book();
}

// The other side is empty: there is nothing to add up, so the order is killed.
TEST_F(FokBook, IntoAnEmptyBookIsKilled) {
    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{18745}, .total_qty = Qty{100},
                                 .arrival_time = Timestamp{1ns},
                                 .time_in_force = TimeInForce::FOK}),
              SubmitResult::Cancelled);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderAccepted{.seq = SeqNum{1}, .id = OrderId{1}, .price = Price{18745},
                      .total_qty = Qty{100}, .arrival_time = Timestamp{1ns}, .side = Side::Buy,
                      .time_in_force = TimeInForce::FOK, .last = false},
        OrderEnded{.seq = SeqNum{2}, .id = OrderId{1}, .unfilled_qty = Qty{100},
                   .reason = EndReason::InsufficientQty, .last = true}
    ));
    EXPECT_FALSE(book.best_bid().has_value());
    expect_sound_book();
}

// ---------- Filled: enough within the limit ----------

// Exactly enough: 60 + 30 = 90 wanted and 90 offered within 18750. It trades over two levels.
TEST_F(FokBook, BuyFillsWhenTheLevelsHoldExactlyEnough) {
    rest_three_asks();

    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{18750}, .total_qty = Qty{90},
                                 .arrival_time = Timestamp{4ns},
                                 .time_in_force = TimeInForce::FOK}),
              SubmitResult::Filled);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderAccepted{.seq = SeqNum{4}, .id = OrderId{1}, .price = Price{18750},
                      .total_qty = Qty{90}, .arrival_time = Timestamp{4ns}, .side = Side::Buy,
                      .time_in_force = TimeInForce::FOK, .last = false},
        Trade{.seq = SeqNum{5}, .trade_id = TradeId{1}, .maker_id = OrderId{10},
              .taker_id = OrderId{1}, .price = Price{18745}, .qty = Qty{60},
              .aggressor = Side::Buy, .last = false},
        OrderRemoved{.seq = SeqNum{6}, .id = OrderId{10}, .side = Side::Sell,
                     .price = Price{18745}, .open_qty = Qty{60}, .reason = RemoveReason::Filled,
                     .last = false},
        Trade{.seq = SeqNum{7}, .trade_id = TradeId{2}, .maker_id = OrderId{11},
              .taker_id = OrderId{1}, .price = Price{18750}, .qty = Qty{30},
              .aggressor = Side::Buy, .last = false},
        OrderRemoved{.seq = SeqNum{8}, .id = OrderId{11}, .side = Side::Sell,
                     .price = Price{18750}, .open_qty = Qty{30}, .reason = RemoveReason::Filled,
                     .last = false},
        OrderEnded{.seq = SeqNum{9}, .id = OrderId{1}, .unfilled_qty = Qty{0},
                   .reason = EndReason::Filled, .last = true}
    ));
    EXPECT_EQ(book.best_ask(), Price{18760});
    expect_sound_book();
}

// Mirror, more than enough in one level: 25 of the 40 bid at 18742 trade, and the bid keeps 15.
TEST_F(FokBook, SellFillsFromPartOfALevel) {
    rest(OrderId{10}, Side::Buy, Price{18742}, Qty{40}, Timestamp{1ns});

    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Sell,
                                 .price = Price{18740}, .total_qty = Qty{25},
                                 .arrival_time = Timestamp{2ns},
                                 .time_in_force = TimeInForce::FOK}),
              SubmitResult::Filled);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderAccepted{.seq = SeqNum{2}, .id = OrderId{1}, .price = Price{18740},
                      .total_qty = Qty{25}, .arrival_time = Timestamp{2ns}, .side = Side::Sell,
                      .time_in_force = TimeInForce::FOK, .last = false},
        Trade{.seq = SeqNum{3}, .trade_id = TradeId{1}, .maker_id = OrderId{10},
              .taker_id = OrderId{1}, .price = Price{18742}, .qty = Qty{25},
              .aggressor = Side::Sell, .last = false},
        OrderReduced{.seq = SeqNum{4}, .id = OrderId{10}, .side = Side::Buy,
                     .price = Price{18742}, .open_qty = Qty{15}, .by = Qty{25},
                     .reason = ReduceReason::Filled, .last = false},
        OrderEnded{.seq = SeqNum{5}, .id = OrderId{1}, .unfilled_qty = Qty{0},
                   .reason = EndReason::Filled, .last = true}
    ));
    EXPECT_FALSE(book.best_ask().has_value());
    expect_sound_book();
}

// A level counts with all its orders: 30 + 30 + 40 at one price are enough for 100, although no
// single order is.
TEST_F(FokBook, EveryOrderAtALevelCounts) {
    rest(OrderId{10}, Side::Sell, Price{18745}, Qty{30}, Timestamp{1ns});
    rest(OrderId{11}, Side::Sell, Price{18745}, Qty{30}, Timestamp{2ns});
    rest(OrderId{12}, Side::Sell, Price{18745}, Qty{40}, Timestamp{3ns});

    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{18745}, .total_qty = Qty{100},
                                 .arrival_time = Timestamp{4ns},
                                 .time_in_force = TimeInForce::FOK}),
              SubmitResult::Filled);

    EXPECT_FALSE(book.best_ask().has_value());
    expect_sound_book();
}

// ---------- Around it ----------

// A killed FOK leaves nothing behind: its id is free again, and it used no trade id, so the next
// trade is still trade 1.
TEST_F(FokBook, AKilledFokLeavesNothingBehind) {
    rest_three_asks();
    ASSERT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{18750}, .total_qty = Qty{100},
                                 .arrival_time = Timestamp{4ns},
                                 .time_in_force = TimeInForce::FOK}),
              SubmitResult::Cancelled);
    recorder.events.clear();

    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{18745}, .total_qty = Qty{60},
                                 .arrival_time = Timestamp{5ns}}),
              SubmitResult::Filled);

    EXPECT_THAT(recorder.events,
                Contains(VariantWith<Trade>(Field("trade_id", &Trade::trade_id, TradeId{1}))));
    expect_sound_book();
}

// The check is for FOK only: the same order as an IOC takes the 90 within its limit and cancels
// the other 10.
TEST_F(FokBook, TheSameOrderAsAnIocStillTrades) {
    rest_three_asks();

    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{18750}, .total_qty = Qty{100},
                                 .arrival_time = Timestamp{4ns},
                                 .time_in_force = TimeInForce::IOC}),
              SubmitResult::Cancelled);

    EXPECT_THAT(recorder.events, Contains(VariantWith<Trade>(_)));
    EXPECT_EQ(book.best_ask(), Price{18760});
    EXPECT_THAT(recorder.events, Contains(VariantWith<OrderEnded>(
        OrderEnded{.seq = SeqNum{9}, .id = OrderId{1}, .unfilled_qty = Qty{10},
                   .reason = EndReason::NoLiquidity, .last = true})));
    expect_sound_book();
}
