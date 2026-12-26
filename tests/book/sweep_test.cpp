// Partial fills and sweeps: one match loop over the storage operations.
// A taker now walks makers in priority order: front to back inside a level, then on to the next
// best level, until it is filled or the next level is beyond its limit. What is left rests at the
// taker's own limit.
//
// Every expected event list below is worked by hand, with the same rules as submit_test.cpp:
// - OrderAccepted (the whole request) first;
// - then, for each maker touched in priority order, a Trade at the maker's price followed by the
//   maker's book change: OrderRemoved (Filled) if it is used up, OrderReduced (Filled) if not;
// - then the taker's final event: OrderAdded if a remainder rests, OrderEnded if not;
// - sequence numbers run on from the setup orders with no gap; only the final event has
//   last = true.
// Every test has a mirror for the other side (bids are sorted the other way, so a mirror is not a
// copy: it walks the bid map from the highest price down).

#include <chrono>
#include <cstdint>
#include <optional>
#include <variant>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "orderbook/book/order_book.hpp"
#include "test_utils.hpp"

using namespace std::chrono_literals;
using namespace orderbook::core;
using orderbook::book::ApplyCancelResult;
using orderbook::book::CancelResult;
using orderbook::book::EndReason;
using orderbook::book::OrderAccepted;
using orderbook::book::OrderAdded;
using orderbook::book::OrderEnded;
using orderbook::book::OrderReduced;
using orderbook::book::OrderRemoved;
using orderbook::book::ReduceReason;
using orderbook::book::RemoveReason;
using orderbook::book::SubmitResult;
using orderbook::book::Trade;

// Named one by one rather than `using namespace ::testing` (see submit_test.cpp).
using ::testing::ElementsAre;
using test_utils::test_owner;

// ---------- Shared setup ----------
class SweepBook : public test_utils::MatchingBook {};

// ---------- Several makers in one level (the PROJECT.md example) ----------

// Asks: A (id 1) 100 @10005, first; B (id 2) 50 @10005. A buy of 120 @10006 takes all 100 of A,
// then 20 of B, both at 10005 (the makers' price). B keeps 30 and stays at the front; the buy is
// filled, so it ends without resting.
TEST_F(SweepBook, BuyWalksTheQueueAndReducesTheLastMaker) {
    rest(OrderId{1}, Side::Sell, Price{10005}, Qty{100}, Timestamp{1ns});
    rest(OrderId{2}, Side::Sell, Price{10005}, Qty{50}, Timestamp{2ns});

    EXPECT_EQ(book.submit_order({.id = OrderId{3}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{10006}, .total_qty = Qty{120},
                                 .arrival_time = Timestamp{3ns}}),
              SubmitResult::Filled);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderAccepted{.seq = SeqNum{3}, .id = OrderId{3}, .price = Price{10006},
                      .total_qty = Qty{120}, .arrival_time = Timestamp{3ns}, .side = Side::Buy,
                      .last = false},
        Trade{.seq = SeqNum{4}, .trade_id = TradeId{1}, .maker_id = OrderId{1},
              .taker_id = OrderId{3}, .price = Price{10005}, .qty = Qty{100},
              .aggressor = Side::Buy, .last = false},
        OrderRemoved{.seq = SeqNum{5}, .id = OrderId{1}, .side = Side::Sell, .price = Price{10005},
                     .open_qty = Qty{100}, .reason = RemoveReason::Filled, .last = false},
        Trade{.seq = SeqNum{6}, .trade_id = TradeId{2}, .maker_id = OrderId{2},
              .taker_id = OrderId{3}, .price = Price{10005}, .qty = Qty{20},
              .aggressor = Side::Buy, .last = false},
        OrderReduced{.seq = SeqNum{7}, .id = OrderId{2}, .side = Side::Sell, .price = Price{10005},
                     .open_qty = Qty{30}, .by = Qty{20},
                     .reason = ReduceReason::Filled, .last = false},
        OrderEnded{.seq = SeqNum{8}, .id = OrderId{3},
                   .unfilled_qty = Qty{0}, .reason = EndReason::Filled,
                   .last = true}
    ));
    EXPECT_EQ(book.best_ask(), Price{10005});
    EXPECT_EQ(book.depth_at(Side::Sell, Price{10005}), Qty{30});
    EXPECT_EQ(book.best_bid(), std::nullopt);
    expect_sound_book();
}

// Asks: A (id 1) 5 @100, then B (id 2) 5 @100, both with the same arrival time. The book goes by
// the order they came in, not by the time, so a buy of 5 takes A and leaves B.
TEST_F(SweepBook, WithEqualArrivalTimesTheOneThatCameFirstTradesFirst) {
    rest(OrderId{1}, Side::Sell, Price{100}, Qty{5}, Timestamp{10ns});
    rest(OrderId{2}, Side::Sell, Price{100}, Qty{5}, Timestamp{10ns});

    EXPECT_EQ(book.submit_order({.id = OrderId{3}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{100}, .total_qty = Qty{5},
                                 .arrival_time = Timestamp{11ns}}),
              SubmitResult::Filled);

    EXPECT_FALSE(book.find_order(OrderId{1}).has_value());
    EXPECT_TRUE(book.find_order(OrderId{2}).has_value());
    expect_sound_book();
}

// Mirror: bids A (id 1) 100 @9995, first; B (id 2) 50 @9995. A sell of 120 @9994 takes 100 of A
// and 20 of B at 9995; B keeps 30.
TEST_F(SweepBook, SellWalksTheQueueAndReducesTheLastMaker) {
    rest(OrderId{1}, Side::Buy, Price{9995}, Qty{100}, Timestamp{1ns});
    rest(OrderId{2}, Side::Buy, Price{9995}, Qty{50}, Timestamp{2ns});

    EXPECT_EQ(book.submit_order({.id = OrderId{3}, .owner = test_owner, .side = Side::Sell,
                                 .price = Price{9994}, .total_qty = Qty{120},
                                 .arrival_time = Timestamp{3ns}}),
              SubmitResult::Filled);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderAccepted{.seq = SeqNum{3}, .id = OrderId{3}, .price = Price{9994},
                      .total_qty = Qty{120}, .arrival_time = Timestamp{3ns}, .side = Side::Sell,
                      .last = false},
        Trade{.seq = SeqNum{4}, .trade_id = TradeId{1}, .maker_id = OrderId{1},
              .taker_id = OrderId{3}, .price = Price{9995}, .qty = Qty{100},
              .aggressor = Side::Sell, .last = false},
        OrderRemoved{.seq = SeqNum{5}, .id = OrderId{1}, .side = Side::Buy, .price = Price{9995},
                     .open_qty = Qty{100}, .reason = RemoveReason::Filled, .last = false},
        Trade{.seq = SeqNum{6}, .trade_id = TradeId{2}, .maker_id = OrderId{2},
              .taker_id = OrderId{3}, .price = Price{9995}, .qty = Qty{20},
              .aggressor = Side::Sell, .last = false},
        OrderReduced{.seq = SeqNum{7}, .id = OrderId{2}, .side = Side::Buy, .price = Price{9995},
                     .open_qty = Qty{30}, .by = Qty{20},
                     .reason = ReduceReason::Filled, .last = false},
        OrderEnded{.seq = SeqNum{8}, .id = OrderId{3},
                   .unfilled_qty = Qty{0}, .reason = EndReason::Filled,
                   .last = true}
    ));
    EXPECT_EQ(book.best_bid(), Price{9995});
    EXPECT_EQ(book.depth_at(Side::Buy, Price{9995}), Qty{30});
    EXPECT_EQ(book.best_ask(), std::nullopt);
    expect_sound_book();
}

// ---------- CME FIFO Example 1 (R0057, "Matching algorithm steps") ----------
// Six buys rest at one price, earliest first: 5, 9, 57, 4, 28, 300. A sell of 50 at that price
// fills orders 1 (5) and 2 (9), then takes 36 of order 3, which keeps 21. Orders 4-6 do not trade.
// CME gives no price; 10000 is used here. Ids 1-6 are CME's order numbers; the taker is id 7.
// Example 2 needs a display-quantity order (an iceberg), which the book does not have yet.

TEST_F(SweepBook, CmeFifoExampleOneSellIntoSixBuys) {
    const std::int64_t quantities[] = {5, 9, 57, 4, 28, 300};
    for (std::int64_t i = 0; i < 6; ++i) {
        rest(OrderId{i + 1}, Side::Buy, Price{10000}, Qty{quantities[i]}, Timestamp{(i + 1) * 1ns});
    }

    EXPECT_EQ(book.submit_order({.id = OrderId{7}, .owner = test_owner, .side = Side::Sell,
                                 .price = Price{10000}, .total_qty = Qty{50},
                                 .arrival_time = Timestamp{7ns}}),
              SubmitResult::Filled);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderAccepted{.seq = SeqNum{7}, .id = OrderId{7}, .price = Price{10000},
                      .total_qty = Qty{50}, .arrival_time = Timestamp{7ns}, .side = Side::Sell,
                      .last = false},
        Trade{.seq = SeqNum{8}, .trade_id = TradeId{1}, .maker_id = OrderId{1},
              .taker_id = OrderId{7}, .price = Price{10000}, .qty = Qty{5},
              .aggressor = Side::Sell, .last = false},
        OrderRemoved{.seq = SeqNum{9}, .id = OrderId{1}, .side = Side::Buy, .price = Price{10000},
                     .open_qty = Qty{5}, .reason = RemoveReason::Filled, .last = false},
        Trade{.seq = SeqNum{10}, .trade_id = TradeId{2}, .maker_id = OrderId{2},
              .taker_id = OrderId{7}, .price = Price{10000}, .qty = Qty{9},
              .aggressor = Side::Sell, .last = false},
        OrderRemoved{.seq = SeqNum{11}, .id = OrderId{2}, .side = Side::Buy, .price = Price{10000},
                     .open_qty = Qty{9}, .reason = RemoveReason::Filled, .last = false},
        Trade{.seq = SeqNum{12}, .trade_id = TradeId{3}, .maker_id = OrderId{3},
              .taker_id = OrderId{7}, .price = Price{10000}, .qty = Qty{36},
              .aggressor = Side::Sell, .last = false},
        OrderReduced{.seq = SeqNum{13}, .id = OrderId{3}, .side = Side::Buy, .price = Price{10000},
                     .open_qty = Qty{21}, .by = Qty{36},
                     .reason = ReduceReason::Filled, .last = false},
        OrderEnded{.seq = SeqNum{14}, .id = OrderId{7},
                   .unfilled_qty = Qty{0}, .reason = EndReason::Filled,
                   .last = true}
    ));
    // 21 + 4 + 28 + 300 = 353 left. Order 3 is still first; each later order has the ones in front.
    EXPECT_EQ(book.depth_at(Side::Buy, Price{10000}), Qty{353});
    EXPECT_EQ(book.queue_ahead(OrderId{3}), Qty{0});
    EXPECT_EQ(book.queue_ahead(OrderId{4}), Qty{21});
    EXPECT_EQ(book.queue_ahead(OrderId{5}), Qty{25});
    EXPECT_EQ(book.queue_ahead(OrderId{6}), Qty{53});
    expect_sound_book();
}

// Mirror: the same six orders as sells and a buy of 50. Same fills, so only the outcome is checked
// here; the event order is pinned by the test above.
TEST_F(SweepBook, CmeFifoExampleOneMirrorBuyIntoSixSells) {
    const std::int64_t quantities[] = {5, 9, 57, 4, 28, 300};
    for (std::int64_t i = 0; i < 6; ++i) {
        rest(OrderId{i + 1}, Side::Sell, Price{10000}, Qty{quantities[i]},
             Timestamp{(i + 1) * 1ns});
    }

    EXPECT_EQ(book.submit_order({.id = OrderId{7}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{10000}, .total_qty = Qty{50},
                                 .arrival_time = Timestamp{7ns}}),
              SubmitResult::Filled);

    EXPECT_EQ(book.find_order(OrderId{1}), std::nullopt);
    EXPECT_EQ(book.find_order(OrderId{2}), std::nullopt);
    ASSERT_TRUE(book.find_order(OrderId{3}).has_value());
    EXPECT_EQ(book.find_order(OrderId{3})->open_qty, Qty{21});
    EXPECT_EQ(book.depth_at(Side::Sell, Price{10000}), Qty{353});
    EXPECT_EQ(book.queue_ahead(OrderId{6}), Qty{53});
    expect_sound_book();
}

// ---------- Several levels ----------

// Asks: 10 @10005 (id 1), 20 @10006 (id 2). A buy of 50 @10010 takes both levels (30) and the
// other 20 rest at the buy's own limit, 10010. Both ask levels are gone.
TEST_F(SweepBook, BuyLargerThanTheWholeSideTakesEveryLevelAndRestsTheRemainder) {
    rest(OrderId{1}, Side::Sell, Price{10005}, Qty{10}, Timestamp{1ns});
    rest(OrderId{2}, Side::Sell, Price{10006}, Qty{20}, Timestamp{2ns});

    EXPECT_EQ(book.submit_order({.id = OrderId{3}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{10010}, .total_qty = Qty{50},
                                 .arrival_time = Timestamp{3ns}}),
              SubmitResult::PartiallyFilled);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderAccepted{.seq = SeqNum{3}, .id = OrderId{3}, .price = Price{10010},
                      .total_qty = Qty{50}, .arrival_time = Timestamp{3ns}, .side = Side::Buy,
                      .last = false},
        Trade{.seq = SeqNum{4}, .trade_id = TradeId{1}, .maker_id = OrderId{1},
              .taker_id = OrderId{3}, .price = Price{10005}, .qty = Qty{10},
              .aggressor = Side::Buy, .last = false},
        OrderRemoved{.seq = SeqNum{5}, .id = OrderId{1}, .side = Side::Sell, .price = Price{10005},
                     .open_qty = Qty{10}, .reason = RemoveReason::Filled, .last = false},
        Trade{.seq = SeqNum{6}, .trade_id = TradeId{2}, .maker_id = OrderId{2},
              .taker_id = OrderId{3}, .price = Price{10006}, .qty = Qty{20},
              .aggressor = Side::Buy, .last = false},
        OrderRemoved{.seq = SeqNum{7}, .id = OrderId{2}, .side = Side::Sell, .price = Price{10006},
                     .open_qty = Qty{20}, .reason = RemoveReason::Filled, .last = false},
        OrderAdded{.seq = SeqNum{8}, .id = OrderId{3}, .side = Side::Buy, .price = Price{10010},
                   .open_qty = Qty{20}, .last = true}
    ));
    EXPECT_EQ(book.best_ask(), std::nullopt);
    EXPECT_EQ(book.best_bid(), Price{10010});
    EXPECT_EQ(book.depth_at(Side::Buy, Price{10010}), Qty{20});
    expect_sound_book();
}

// Mirror: bids 10 @9995 (id 1), 20 @9994 (id 2). A sell of 50 @9990 takes both (best bid first)
// and 20 rest at 9990.
TEST_F(SweepBook, SellLargerThanTheWholeSideTakesEveryLevelAndRestsTheRemainder) {
    rest(OrderId{1}, Side::Buy, Price{9995}, Qty{10}, Timestamp{1ns});
    rest(OrderId{2}, Side::Buy, Price{9994}, Qty{20}, Timestamp{2ns});

    EXPECT_EQ(book.submit_order({.id = OrderId{3}, .owner = test_owner, .side = Side::Sell,
                                 .price = Price{9990}, .total_qty = Qty{50},
                                 .arrival_time = Timestamp{3ns}}),
              SubmitResult::PartiallyFilled);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderAccepted{.seq = SeqNum{3}, .id = OrderId{3}, .price = Price{9990},
                      .total_qty = Qty{50}, .arrival_time = Timestamp{3ns}, .side = Side::Sell,
                      .last = false},
        Trade{.seq = SeqNum{4}, .trade_id = TradeId{1}, .maker_id = OrderId{1},
              .taker_id = OrderId{3}, .price = Price{9995}, .qty = Qty{10},
              .aggressor = Side::Sell, .last = false},
        OrderRemoved{.seq = SeqNum{5}, .id = OrderId{1}, .side = Side::Buy, .price = Price{9995},
                     .open_qty = Qty{10}, .reason = RemoveReason::Filled, .last = false},
        Trade{.seq = SeqNum{6}, .trade_id = TradeId{2}, .maker_id = OrderId{2},
              .taker_id = OrderId{3}, .price = Price{9994}, .qty = Qty{20},
              .aggressor = Side::Sell, .last = false},
        OrderRemoved{.seq = SeqNum{7}, .id = OrderId{2}, .side = Side::Buy, .price = Price{9994},
                     .open_qty = Qty{20}, .reason = RemoveReason::Filled, .last = false},
        OrderAdded{.seq = SeqNum{8}, .id = OrderId{3}, .side = Side::Sell, .price = Price{9990},
                   .open_qty = Qty{20}, .last = true}
    ));
    EXPECT_EQ(book.best_bid(), std::nullopt);
    EXPECT_EQ(book.best_ask(), Price{9990});
    EXPECT_EQ(book.depth_at(Side::Sell, Price{9990}), Qty{20});
    expect_sound_book();
}

// Asks: 10 @10005 (id 1), 20 @10006 (id 2), 30 @10007 (id 3). A buy of 40 @10007 takes all 10 at
// 10005 and all 20 at 10006 (both removed), then 10 of the 30 at 10007, which keeps 20. The buy is
// filled, so it ends without resting; the best ask is 10007 with 20 left.
TEST_F(SweepBook, BuySweepsThreeLevelsAndReducesTheLastMaker) {
    rest(OrderId{1}, Side::Sell, Price{10005}, Qty{10}, Timestamp{1ns});
    rest(OrderId{2}, Side::Sell, Price{10006}, Qty{20}, Timestamp{2ns});
    rest(OrderId{3}, Side::Sell, Price{10007}, Qty{30}, Timestamp{3ns});

    EXPECT_EQ(book.submit_order({.id = OrderId{4}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{10007}, .total_qty = Qty{40},
                                 .arrival_time = Timestamp{4ns}}),
              SubmitResult::Filled);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderAccepted{.seq = SeqNum{4}, .id = OrderId{4}, .price = Price{10007},
                      .total_qty = Qty{40}, .arrival_time = Timestamp{4ns}, .side = Side::Buy,
                      .last = false},
        Trade{.seq = SeqNum{5}, .trade_id = TradeId{1}, .maker_id = OrderId{1},
              .taker_id = OrderId{4}, .price = Price{10005}, .qty = Qty{10},
              .aggressor = Side::Buy, .last = false},
        OrderRemoved{.seq = SeqNum{6}, .id = OrderId{1}, .side = Side::Sell, .price = Price{10005},
                     .open_qty = Qty{10}, .reason = RemoveReason::Filled, .last = false},
        Trade{.seq = SeqNum{7}, .trade_id = TradeId{2}, .maker_id = OrderId{2},
              .taker_id = OrderId{4}, .price = Price{10006}, .qty = Qty{20},
              .aggressor = Side::Buy, .last = false},
        OrderRemoved{.seq = SeqNum{8}, .id = OrderId{2}, .side = Side::Sell, .price = Price{10006},
                     .open_qty = Qty{20}, .reason = RemoveReason::Filled, .last = false},
        Trade{.seq = SeqNum{9}, .trade_id = TradeId{3}, .maker_id = OrderId{3},
              .taker_id = OrderId{4}, .price = Price{10007}, .qty = Qty{10},
              .aggressor = Side::Buy, .last = false},
        OrderReduced{.seq = SeqNum{10}, .id = OrderId{3}, .side = Side::Sell, .price = Price{10007},
                     .open_qty = Qty{20}, .by = Qty{10},
                     .reason = ReduceReason::Filled, .last = false},
        OrderEnded{.seq = SeqNum{11}, .id = OrderId{4},
                   .unfilled_qty = Qty{0}, .reason = EndReason::Filled,
                   .last = true}
    ));
    EXPECT_EQ(book.best_ask(), Price{10007});
    EXPECT_EQ(book.depth_at(Side::Sell, Price{10007}), Qty{20});
    EXPECT_EQ(book.best_bid(), std::nullopt);
    expect_sound_book();
}

// Mirror: bids 10 @9995 (id 1), 20 @9994 (id 2), 30 @9993 (id 3). A sell of 40 @9993 takes 10 at
// 9995 and 20 at 9994 (both removed), then 10 of the 30 at 9993, which keeps 20.
TEST_F(SweepBook, SellSweepsThreeLevelsAndReducesTheLastMaker) {
    rest(OrderId{1}, Side::Buy, Price{9995}, Qty{10}, Timestamp{1ns});
    rest(OrderId{2}, Side::Buy, Price{9994}, Qty{20}, Timestamp{2ns});
    rest(OrderId{3}, Side::Buy, Price{9993}, Qty{30}, Timestamp{3ns});

    EXPECT_EQ(book.submit_order({.id = OrderId{4}, .owner = test_owner, .side = Side::Sell,
                                 .price = Price{9993}, .total_qty = Qty{40},
                                 .arrival_time = Timestamp{4ns}}),
              SubmitResult::Filled);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderAccepted{.seq = SeqNum{4}, .id = OrderId{4}, .price = Price{9993},
                      .total_qty = Qty{40}, .arrival_time = Timestamp{4ns}, .side = Side::Sell,
                      .last = false},
        Trade{.seq = SeqNum{5}, .trade_id = TradeId{1}, .maker_id = OrderId{1},
              .taker_id = OrderId{4}, .price = Price{9995}, .qty = Qty{10},
              .aggressor = Side::Sell, .last = false},
        OrderRemoved{.seq = SeqNum{6}, .id = OrderId{1}, .side = Side::Buy, .price = Price{9995},
                     .open_qty = Qty{10}, .reason = RemoveReason::Filled, .last = false},
        Trade{.seq = SeqNum{7}, .trade_id = TradeId{2}, .maker_id = OrderId{2},
              .taker_id = OrderId{4}, .price = Price{9994}, .qty = Qty{20},
              .aggressor = Side::Sell, .last = false},
        OrderRemoved{.seq = SeqNum{8}, .id = OrderId{2}, .side = Side::Buy, .price = Price{9994},
                     .open_qty = Qty{20}, .reason = RemoveReason::Filled, .last = false},
        Trade{.seq = SeqNum{9}, .trade_id = TradeId{3}, .maker_id = OrderId{3},
              .taker_id = OrderId{4}, .price = Price{9993}, .qty = Qty{10},
              .aggressor = Side::Sell, .last = false},
        OrderReduced{.seq = SeqNum{10}, .id = OrderId{3}, .side = Side::Buy, .price = Price{9993},
                     .open_qty = Qty{20}, .by = Qty{10},
                     .reason = ReduceReason::Filled, .last = false},
        OrderEnded{.seq = SeqNum{11}, .id = OrderId{4},
                   .unfilled_qty = Qty{0}, .reason = EndReason::Filled,
                   .last = true}
    ));
    EXPECT_EQ(book.best_bid(), Price{9993});
    EXPECT_EQ(book.depth_at(Side::Buy, Price{9993}), Qty{20});
    EXPECT_EQ(book.best_ask(), std::nullopt);
    expect_sound_book();
}

// ---------- Trap tests, each named after the mistake it catches ----------

// Trap: a crossing limit that matches one level only. Asks 10 @10005 (id 1), 20 @10006 (id 2).
// A buy of 30 @10006 reaches both levels, so both makers fill and nothing rests: the book is
// empty. A one-level matcher would rest 20 @10006 against the 20 still asking 10006 (crossed).
TEST_F(SweepBook, TrapBuyTradesEveryLevelItReaches) {
    rest(OrderId{1}, Side::Sell, Price{10005}, Qty{10}, Timestamp{1ns});
    rest(OrderId{2}, Side::Sell, Price{10006}, Qty{20}, Timestamp{2ns});

    EXPECT_EQ(book.submit_order({.id = OrderId{3}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{10006}, .total_qty = Qty{30},
                                 .arrival_time = Timestamp{3ns}}),
              SubmitResult::Filled);

    EXPECT_EQ(book.best_ask(), std::nullopt);
    EXPECT_EQ(book.best_bid(), std::nullopt);
    expect_sound_book();
}

// Mirror: bids 10 @9995 (id 1), 20 @9994 (id 2); a sell of 30 @9994 takes both.
TEST_F(SweepBook, TrapSellTradesEveryLevelItReaches) {
    rest(OrderId{1}, Side::Buy, Price{9995}, Qty{10}, Timestamp{1ns});
    rest(OrderId{2}, Side::Buy, Price{9994}, Qty{20}, Timestamp{2ns});

    EXPECT_EQ(book.submit_order({.id = OrderId{3}, .owner = test_owner, .side = Side::Sell,
                                 .price = Price{9994}, .total_qty = Qty{30},
                                 .arrival_time = Timestamp{3ns}}),
              SubmitResult::Filled);

    EXPECT_EQ(book.best_bid(), std::nullopt);
    EXPECT_EQ(book.best_ask(), std::nullopt);
    expect_sound_book();
}

// Trap: a marketable limit that sweeps past its own limit. Asks 10 @10005 (id 1), 30 @10008
// (id 2). A buy of 40 @10007 takes the 10 at 10005, then must stop: 10008 is above its limit. The
// other 30 rest at 10007 and the ask at 10008 is untouched.
TEST_F(SweepBook, TrapBuyStopsAtItsOwnLimit) {
    rest(OrderId{1}, Side::Sell, Price{10005}, Qty{10}, Timestamp{1ns});
    rest(OrderId{2}, Side::Sell, Price{10008}, Qty{30}, Timestamp{2ns});

    EXPECT_EQ(book.submit_order({.id = OrderId{3}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{10007}, .total_qty = Qty{40},
                                 .arrival_time = Timestamp{3ns}}),
              SubmitResult::PartiallyFilled);

    EXPECT_EQ(book.best_bid(), Price{10007});
    EXPECT_EQ(book.depth_at(Side::Buy, Price{10007}), Qty{30});
    EXPECT_EQ(book.best_ask(), Price{10008});
    EXPECT_EQ(book.depth_at(Side::Sell, Price{10008}), Qty{30});
    expect_sound_book();
}

// Mirror: bids 10 @9995 (id 1), 30 @9992 (id 2). A sell of 40 @9993 takes the 10 at 9995 and
// stops; 30 rest at 9993 and the bid at 9992 is untouched.
TEST_F(SweepBook, TrapSellStopsAtItsOwnLimit) {
    rest(OrderId{1}, Side::Buy, Price{9995}, Qty{10}, Timestamp{1ns});
    rest(OrderId{2}, Side::Buy, Price{9992}, Qty{30}, Timestamp{2ns});

    EXPECT_EQ(book.submit_order({.id = OrderId{3}, .owner = test_owner, .side = Side::Sell,
                                 .price = Price{9993}, .total_qty = Qty{40},
                                 .arrival_time = Timestamp{3ns}}),
              SubmitResult::PartiallyFilled);

    EXPECT_EQ(book.best_ask(), Price{9993});
    EXPECT_EQ(book.depth_at(Side::Sell, Price{9993}), Qty{30});
    EXPECT_EQ(book.best_bid(), Price{9992});
    EXPECT_EQ(book.depth_at(Side::Buy, Price{9992}), Qty{30});
    expect_sound_book();
}

// Trap: a stale best price after a level empties. Asks 10 @10005 (id 1), 20 @10006 (id 2). A buy
// of 10 @10005 empties the 10005 level; the best ask must move on to 10006.
TEST_F(SweepBook, TrapBestAskMovesOnWhenItsLevelEmpties) {
    rest(OrderId{1}, Side::Sell, Price{10005}, Qty{10}, Timestamp{1ns});
    rest(OrderId{2}, Side::Sell, Price{10006}, Qty{20}, Timestamp{2ns});

    EXPECT_EQ(book.submit_order({.id = OrderId{3}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{10005}, .total_qty = Qty{10},
                                 .arrival_time = Timestamp{3ns}}),
              SubmitResult::Filled);

    EXPECT_EQ(book.best_ask(), Price{10006});
    EXPECT_EQ(book.depth_at(Side::Sell, Price{10005}), Qty{0});
    expect_sound_book();
}

// Mirror: bids 10 @9995 (id 1), 20 @9994 (id 2); a sell of 10 @9995 empties 9995, best bid 9994.
TEST_F(SweepBook, TrapBestBidMovesOnWhenItsLevelEmpties) {
    rest(OrderId{1}, Side::Buy, Price{9995}, Qty{10}, Timestamp{1ns});
    rest(OrderId{2}, Side::Buy, Price{9994}, Qty{20}, Timestamp{2ns});

    EXPECT_EQ(book.submit_order({.id = OrderId{3}, .owner = test_owner, .side = Side::Sell,
                                 .price = Price{9995}, .total_qty = Qty{10},
                                 .arrival_time = Timestamp{3ns}}),
              SubmitResult::Filled);

    EXPECT_EQ(book.best_bid(), Price{9994});
    EXPECT_EQ(book.depth_at(Side::Buy, Price{9995}), Qty{0});
    expect_sound_book();
}

// Trap: a filled maker left in the id index. After the PROJECT.md sweep, A (id 1) is gone: it
// cannot be found, has no queue position, and both cancels refuse it as unknown.
TEST_F(SweepBook, TrapFilledAskLeavesTheIndex) {
    rest(OrderId{1}, Side::Sell, Price{10005}, Qty{100}, Timestamp{1ns});
    rest(OrderId{2}, Side::Sell, Price{10005}, Qty{50}, Timestamp{2ns});
    ASSERT_EQ(book.submit_order({.id = OrderId{3}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{10006}, .total_qty = Qty{120},
                                 .arrival_time = Timestamp{3ns}}),
              SubmitResult::Filled);

    EXPECT_EQ(book.find_order(OrderId{1}), std::nullopt);
    EXPECT_EQ(book.queue_ahead(OrderId{1}), std::nullopt);
    EXPECT_EQ(book.cancel_order({.id = OrderId{1}, .owner = test_owner}),
              CancelResult::UnknownOrderId);
    EXPECT_EQ(book.apply_cancel(OrderId{1}), ApplyCancelResult::UnknownOrderId);
    expect_sound_book();
}

// Mirror: bids A (id 1) 100, B (id 2) 50 @9995; a sell of 120 @9994 fills A, which is then unknown.
TEST_F(SweepBook, TrapFilledBidLeavesTheIndex) {
    rest(OrderId{1}, Side::Buy, Price{9995}, Qty{100}, Timestamp{1ns});
    rest(OrderId{2}, Side::Buy, Price{9995}, Qty{50}, Timestamp{2ns});
    ASSERT_EQ(book.submit_order({.id = OrderId{3}, .owner = test_owner, .side = Side::Sell,
                                 .price = Price{9994}, .total_qty = Qty{120},
                                 .arrival_time = Timestamp{3ns}}),
              SubmitResult::Filled);

    EXPECT_EQ(book.find_order(OrderId{1}), std::nullopt);
    EXPECT_EQ(book.queue_ahead(OrderId{1}), std::nullopt);
    EXPECT_EQ(book.cancel_order({.id = OrderId{1}, .owner = test_owner}),
              CancelResult::UnknownOrderId);
    EXPECT_EQ(book.apply_cancel(OrderId{1}), ApplyCancelResult::UnknownOrderId);
    expect_sound_book();
}

// Trap: a partial fill that demotes the maker to the tail (or forgets to lower its quantity or its
// level's depth). Asks at 10005: A (id 1) 100, B (id 2) 50, D (id 4) 40. A buy of 120 fills A and
// takes 20 of B. B keeps 30, keeps its arrival time and stays in front of D: D has 30 ahead.
// Depth 30 + 40 = 70.
TEST_F(SweepBook, TrapPartlyFilledAskKeepsItsPlace) {
    rest(OrderId{1}, Side::Sell, Price{10005}, Qty{100}, Timestamp{1ns});
    rest(OrderId{2}, Side::Sell, Price{10005}, Qty{50}, Timestamp{2ns});
    rest(OrderId{4}, Side::Sell, Price{10005}, Qty{40}, Timestamp{3ns});
    ASSERT_EQ(book.submit_order({.id = OrderId{3}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{10006}, .total_qty = Qty{120},
                                 .arrival_time = Timestamp{4ns}}),
              SubmitResult::Filled);

    ASSERT_TRUE(book.find_order(OrderId{2}).has_value());
    EXPECT_EQ(book.find_order(OrderId{2})->open_qty, Qty{30});
    EXPECT_EQ(book.find_order(OrderId{2})->arrival_time, Timestamp{2ns});
    EXPECT_EQ(book.queue_ahead(OrderId{2}), Qty{0});
    EXPECT_EQ(book.queue_ahead(OrderId{4}), Qty{30});
    EXPECT_EQ(book.depth_at(Side::Sell, Price{10005}), Qty{70});
    expect_sound_book();
}

// Mirror: bids at 9995: A (id 1) 100, B (id 2) 50, D (id 4) 40; a sell of 120 @9994.
TEST_F(SweepBook, TrapPartlyFilledBidKeepsItsPlace) {
    rest(OrderId{1}, Side::Buy, Price{9995}, Qty{100}, Timestamp{1ns});
    rest(OrderId{2}, Side::Buy, Price{9995}, Qty{50}, Timestamp{2ns});
    rest(OrderId{4}, Side::Buy, Price{9995}, Qty{40}, Timestamp{3ns});
    ASSERT_EQ(book.submit_order({.id = OrderId{3}, .owner = test_owner, .side = Side::Sell,
                                 .price = Price{9994}, .total_qty = Qty{120},
                                 .arrival_time = Timestamp{4ns}}),
              SubmitResult::Filled);

    ASSERT_TRUE(book.find_order(OrderId{2}).has_value());
    EXPECT_EQ(book.find_order(OrderId{2})->open_qty, Qty{30});
    EXPECT_EQ(book.find_order(OrderId{2})->arrival_time, Timestamp{2ns});
    EXPECT_EQ(book.queue_ahead(OrderId{2}), Qty{0});
    EXPECT_EQ(book.queue_ahead(OrderId{4}), Qty{30});
    EXPECT_EQ(book.depth_at(Side::Buy, Price{9995}), Qty{70});
    expect_sound_book();
}

// Trap: recursion in sweeps. 100,000 asks of 1 lot, one per price from 10001 up. One buy of
// 100,000 @110000 takes them all. A loop handles any length; a matcher that calls itself once per
// maker goes 100,000 calls deep and may run out of stack, especially under ASan, which makes every
// call's frame larger. Passing here is evidence of a loop, not proof (one side is enough: the
// depth problem does not depend on the side).
TEST_F(SweepBook, TrapLongSweepUsesALoop) {
    constexpr std::int64_t makers = 100'000;
    for (std::int64_t i = 0; i < makers; ++i) {
        rest(OrderId{i + 1}, Side::Sell, Price{10001 + i}, Qty{1}, Timestamp{1ns});
    }

    EXPECT_EQ(book.submit_order({.id = OrderId{makers + 1}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{10000 + makers}, .total_qty = Qty{makers},
                                 .arrival_time = Timestamp{2ns}}),
              SubmitResult::Filled);

    std::int64_t trades = 0;
    for (const auto& event : recorder.events) {
        if (std::holds_alternative<Trade>(event)) ++trades;
    }
    EXPECT_EQ(trades, makers);
    EXPECT_EQ(book.best_ask(), std::nullopt);
    EXPECT_EQ(book.best_bid(), std::nullopt);
    expect_sound_book();
}
