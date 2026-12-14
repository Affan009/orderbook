// modify_order, the trader's call to change a resting order's price or quantity. Unlike
// apply_modify, a new price that crosses the book trades first, like a new order.
//
// Every expected event list below is worked by hand from these rules:
// - a modify's quantity is the order's new total; what is open after it is that total minus what
//   has already traded (in_flight_test.cpp covers orders that have traded).
// - an accepted modify opens with OrderModified: the order's id and side, the new price, the
//   quantity open after the modify, and the request's time.
// - same price and not larger keeps the order's priority: a smaller quantity sends OrderReduced
//   (reason Modified); the same quantity sends nothing more, so OrderModified carries last.
// - anything else loses priority: OrderRemoved (reason Modified, old price and quantity), then the
//   order meets the book as a taker exactly as in submit (each Trade at the maker's price, then the
//   maker's change), then OrderAdded for what is left, or OrderEnded (Filled) if nothing is.
// - a refused modify sends OrderRejected (operation Modify) and changes nothing.
// - only the final event has last = true; sequence numbers and trade ids run on with no gap.

#include <chrono>
#include <optional>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "orderbook/book/order_book.hpp"
#include "test_utils.hpp"

using namespace std::chrono_literals;
using namespace orderbook::core;
using orderbook::book::CancelResult;
using orderbook::book::EndReason;
using orderbook::book::ModifyResult;
using orderbook::book::Operation;
using orderbook::book::OrderAdded;
using orderbook::book::OrderEnded;
using orderbook::book::OrderModified;
using orderbook::book::OrderReduced;
using orderbook::book::OrderRejected;
using orderbook::book::OrderRemoved;
using orderbook::book::ReduceReason;
using orderbook::book::RemoveReason;
using orderbook::book::SubmitResult;
using orderbook::book::Trade;

// Named one by one rather than `using namespace ::testing` (see submit_test.cpp).
using ::testing::ElementsAre;
using test_utils::test_owner;

// ---------- Shared setup ----------
class ModifyBook : public test_utils::MatchingBook {};

// ---------- Keeps priority ----------

// Bids 1 (100 @18742, first) and 2 (50 @18742). 1 goes down to 60 at the same price: it keeps its
// place in front of 2 and its own arrival time.
TEST_F(ModifyBook, SmallerQuantityAtTheSamePriceKeepsPriority) {
    rest(OrderId{1}, Side::Buy, Price{18742}, Qty{100}, Timestamp{1ns});
    rest(OrderId{2}, Side::Buy, Price{18742}, Qty{50}, Timestamp{2ns});

    EXPECT_EQ(book.modify_order({.id = OrderId{1}, .owner = test_owner, .price = Price{18742},
                                 .total_qty = Qty{60}, .arrival_time = Timestamp{9ns}}),
              ModifyResult::KeptPriority);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderModified{.seq = SeqNum{3}, .id = OrderId{1}, .price = Price{18742},
                      .open_qty = Qty{60}, .arrival_time = Timestamp{9ns}, .side = Side::Buy,
                      .last = false},
        OrderReduced{.seq = SeqNum{4}, .id = OrderId{1}, .side = Side::Buy, .price = Price{18742},
                     .open_qty = Qty{60}, .by = Qty{40},
                     .reason = ReduceReason::Modified, .last = true}
    ));
    EXPECT_EQ(book.queue_ahead(OrderId{1}), Qty{0});
    EXPECT_EQ(book.queue_ahead(OrderId{2}), Qty{60});
    EXPECT_EQ(book.find_order(OrderId{1})->arrival_time, Timestamp{1ns});
    expect_sound_book();
}

// Asking for what the order already has changes nothing, but the trader still gets an answer:
// OrderModified alone, carrying last.
TEST_F(ModifyBook, SameTermsChangeNothingButStillSendOrderModified) {
    rest(OrderId{1}, Side::Buy, Price{18742}, Qty{100}, Timestamp{1ns});
    rest(OrderId{2}, Side::Buy, Price{18742}, Qty{50}, Timestamp{2ns});

    EXPECT_EQ(book.modify_order({.id = OrderId{1}, .owner = test_owner, .price = Price{18742},
                                 .total_qty = Qty{100}, .arrival_time = Timestamp{9ns}}),
              ModifyResult::Unchanged);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderModified{.seq = SeqNum{3}, .id = OrderId{1}, .price = Price{18742},
                      .open_qty = Qty{100}, .arrival_time = Timestamp{9ns}, .side = Side::Buy,
                      .last = true}
    ));
    EXPECT_EQ(book.queue_ahead(OrderId{1}), Qty{0});
    EXPECT_EQ(book.find_order(OrderId{1})->arrival_time, Timestamp{1ns});
    EXPECT_EQ(book.depth_at(Side::Buy, Price{18742}), Qty{150});
    expect_sound_book();
}

// ---------- Loses priority, no trade ----------

// 1 goes up from 100 to 150 at the same price: it goes behind 2 and takes the request's time.
TEST_F(ModifyBook, LargerQuantityAtTheSamePriceLosesPriority) {
    rest(OrderId{1}, Side::Buy, Price{18742}, Qty{100}, Timestamp{1ns});
    rest(OrderId{2}, Side::Buy, Price{18742}, Qty{50}, Timestamp{2ns});

    EXPECT_EQ(book.modify_order({.id = OrderId{1}, .owner = test_owner, .price = Price{18742},
                                 .total_qty = Qty{150}, .arrival_time = Timestamp{9ns}}),
              ModifyResult::LostPriority);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderModified{.seq = SeqNum{3}, .id = OrderId{1}, .price = Price{18742},
                      .open_qty = Qty{150}, .arrival_time = Timestamp{9ns}, .side = Side::Buy,
                      .last = false},
        OrderRemoved{.seq = SeqNum{4}, .id = OrderId{1}, .side = Side::Buy, .price = Price{18742},
                     .open_qty = Qty{100}, .reason = RemoveReason::Modified, .last = false},
        OrderAdded{.seq = SeqNum{5}, .id = OrderId{1}, .side = Side::Buy, .price = Price{18742},
                   .open_qty = Qty{150}, .last = true}
    ));
    EXPECT_EQ(book.queue_ahead(OrderId{2}), Qty{0});
    EXPECT_EQ(book.queue_ahead(OrderId{1}), Qty{50});
    EXPECT_EQ(book.find_order(OrderId{1})->arrival_time, Timestamp{9ns});
    expect_sound_book();
}

// A new price loses priority even when the quantity goes down. Bid 1 (100 @18742) moves to 18743
// with 60; the ask at 18745 is not reached, so nothing trades.
TEST_F(ModifyBook, NewPriceThatDoesNotCrossLosesPriority) {
    rest(OrderId{10}, Side::Sell, Price{18745}, Qty{75}, Timestamp{1ns});
    rest(OrderId{1}, Side::Buy, Price{18742}, Qty{100}, Timestamp{2ns});

    EXPECT_EQ(book.modify_order({.id = OrderId{1}, .owner = test_owner, .price = Price{18743},
                                 .total_qty = Qty{60}, .arrival_time = Timestamp{9ns}}),
              ModifyResult::LostPriority);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderModified{.seq = SeqNum{3}, .id = OrderId{1}, .price = Price{18743},
                      .open_qty = Qty{60}, .arrival_time = Timestamp{9ns}, .side = Side::Buy,
                      .last = false},
        OrderRemoved{.seq = SeqNum{4}, .id = OrderId{1}, .side = Side::Buy, .price = Price{18742},
                     .open_qty = Qty{100}, .reason = RemoveReason::Modified, .last = false},
        OrderAdded{.seq = SeqNum{5}, .id = OrderId{1}, .side = Side::Buy, .price = Price{18743},
                   .open_qty = Qty{60}, .last = true}
    ));
    EXPECT_EQ(book.best_bid(), Price{18743});
    EXPECT_EQ(book.depth_at(Side::Buy, Price{18742}), Qty{0});
    EXPECT_EQ(book.depth_at(Side::Sell, Price{18745}), Qty{75});
    expect_sound_book();
}

// ---------- A new price that crosses trades first ----------

// Bid 1 (50 @18742), ask 7 (30 @18745). 1 moves up to 18745: it buys all 30 of 7 at 18745, and
// the 20 left rest as the new best bid. Without matching, the book would be left crossed.
TEST_F(ModifyBook, CrossingModifyTradesThenRestsTheRest) {
    rest(OrderId{1}, Side::Buy, Price{18742}, Qty{50}, Timestamp{1ns});
    rest(OrderId{7}, Side::Sell, Price{18745}, Qty{30}, Timestamp{2ns});

    EXPECT_EQ(book.modify_order({.id = OrderId{1}, .owner = test_owner, .price = Price{18745},
                                 .total_qty = Qty{50}, .arrival_time = Timestamp{9ns}}),
              ModifyResult::PartiallyFilled);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderModified{.seq = SeqNum{3}, .id = OrderId{1}, .price = Price{18745},
                      .open_qty = Qty{50}, .arrival_time = Timestamp{9ns}, .side = Side::Buy,
                      .last = false},
        OrderRemoved{.seq = SeqNum{4}, .id = OrderId{1}, .side = Side::Buy, .price = Price{18742},
                     .open_qty = Qty{50}, .reason = RemoveReason::Modified, .last = false},
        Trade{.seq = SeqNum{5}, .trade_id = TradeId{1}, .maker_id = OrderId{7},
              .taker_id = OrderId{1}, .price = Price{18745}, .qty = Qty{30},
              .aggressor = Side::Buy, .last = false},
        OrderRemoved{.seq = SeqNum{6}, .id = OrderId{7}, .side = Side::Sell, .price = Price{18745},
                     .open_qty = Qty{30}, .reason = RemoveReason::Filled, .last = false},
        OrderAdded{.seq = SeqNum{7}, .id = OrderId{1}, .side = Side::Buy, .price = Price{18745},
                   .open_qty = Qty{20}, .last = true}
    ));
    EXPECT_EQ(book.best_bid(), Price{18745});
    EXPECT_EQ(book.best_ask(), std::nullopt);
    EXPECT_EQ(book.find_order(OrderId{1})->open_qty, Qty{20});
    EXPECT_EQ(book.find_order(OrderId{1})->arrival_time, Timestamp{9ns});
    expect_sound_book();
}

// Mirror on the ask side, and the whole order trades: ask 7 (50 @18745) drops to 18742 into bid 1
// (80 @18742). 7 sells all 50 at 18742 and ends without resting again; 1 keeps 30.
TEST_F(ModifyBook, CrossingModifyCanFillTheWholeOrder) {
    rest(OrderId{1}, Side::Buy, Price{18742}, Qty{80}, Timestamp{1ns});
    rest(OrderId{7}, Side::Sell, Price{18745}, Qty{50}, Timestamp{2ns});

    EXPECT_EQ(book.modify_order({.id = OrderId{7}, .owner = test_owner, .price = Price{18742},
                                 .total_qty = Qty{50}, .arrival_time = Timestamp{9ns}}),
              ModifyResult::Filled);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderModified{.seq = SeqNum{3}, .id = OrderId{7}, .price = Price{18742},
                      .open_qty = Qty{50}, .arrival_time = Timestamp{9ns}, .side = Side::Sell,
                      .last = false},
        OrderRemoved{.seq = SeqNum{4}, .id = OrderId{7}, .side = Side::Sell, .price = Price{18745},
                     .open_qty = Qty{50}, .reason = RemoveReason::Modified, .last = false},
        Trade{.seq = SeqNum{5}, .trade_id = TradeId{1}, .maker_id = OrderId{1},
              .taker_id = OrderId{7}, .price = Price{18742}, .qty = Qty{50},
              .aggressor = Side::Sell, .last = false},
        OrderReduced{.seq = SeqNum{6}, .id = OrderId{1}, .side = Side::Buy, .price = Price{18742},
                     .open_qty = Qty{30}, .by = Qty{50},
                     .reason = ReduceReason::Filled, .last = false},
        OrderEnded{.seq = SeqNum{7}, .id = OrderId{7}, .unfilled_qty = Qty{0},
                   .reason = EndReason::Filled, .last = true}
    ));
    EXPECT_FALSE(book.find_order(OrderId{7}).has_value());
    EXPECT_EQ(book.best_ask(), std::nullopt);
    EXPECT_EQ(book.depth_at(Side::Buy, Price{18742}), Qty{30});
    expect_sound_book();
}

// Asks 7 (20 @18744) and 8 (20 @18745). Bid 1 (30 @18740) moves to 18746 with 50: it walks both
// levels, best first, each trade at the maker's price (not 18746), and rests 10 @18746.
TEST_F(ModifyBook, CrossingModifySweepsLevelsAtTheMakersPrices) {
    rest(OrderId{7}, Side::Sell, Price{18744}, Qty{20}, Timestamp{1ns});
    rest(OrderId{8}, Side::Sell, Price{18745}, Qty{20}, Timestamp{2ns});
    rest(OrderId{1}, Side::Buy, Price{18740}, Qty{30}, Timestamp{3ns});

    EXPECT_EQ(book.modify_order({.id = OrderId{1}, .owner = test_owner, .price = Price{18746},
                                 .total_qty = Qty{50}, .arrival_time = Timestamp{9ns}}),
              ModifyResult::PartiallyFilled);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderModified{.seq = SeqNum{4}, .id = OrderId{1}, .price = Price{18746},
                      .open_qty = Qty{50}, .arrival_time = Timestamp{9ns}, .side = Side::Buy,
                      .last = false},
        OrderRemoved{.seq = SeqNum{5}, .id = OrderId{1}, .side = Side::Buy, .price = Price{18740},
                     .open_qty = Qty{30}, .reason = RemoveReason::Modified, .last = false},
        Trade{.seq = SeqNum{6}, .trade_id = TradeId{1}, .maker_id = OrderId{7},
              .taker_id = OrderId{1}, .price = Price{18744}, .qty = Qty{20},
              .aggressor = Side::Buy, .last = false},
        OrderRemoved{.seq = SeqNum{7}, .id = OrderId{7}, .side = Side::Sell, .price = Price{18744},
                     .open_qty = Qty{20}, .reason = RemoveReason::Filled, .last = false},
        Trade{.seq = SeqNum{8}, .trade_id = TradeId{2}, .maker_id = OrderId{8},
              .taker_id = OrderId{1}, .price = Price{18745}, .qty = Qty{20},
              .aggressor = Side::Buy, .last = false},
        OrderRemoved{.seq = SeqNum{9}, .id = OrderId{8}, .side = Side::Sell, .price = Price{18745},
                     .open_qty = Qty{20}, .reason = RemoveReason::Filled, .last = false},
        OrderAdded{.seq = SeqNum{10}, .id = OrderId{1}, .side = Side::Buy, .price = Price{18746},
                   .open_qty = Qty{10}, .last = true}
    ));
    EXPECT_EQ(book.best_bid(), Price{18746});
    EXPECT_EQ(book.best_ask(), std::nullopt);
    expect_sound_book();
}

// ---------- Refused before any change ----------

// An id that is not resting is refused; no_order_id can never rest, so it is refused the same way.
TEST_F(ModifyBook, UnknownIdIsRejectedAndChangesNothing) {
    rest(OrderId{1}, Side::Buy, Price{18742}, Qty{100}, Timestamp{1ns});

    EXPECT_EQ(book.modify_order({.id = OrderId{99}, .owner = test_owner, .price = Price{18743},
                                 .total_qty = Qty{10}, .arrival_time = Timestamp{9ns}}),
              ModifyResult::UnknownOrderId);
    EXPECT_EQ(book.modify_order({.id = no_order_id, .owner = test_owner, .price = Price{18743},
                                 .total_qty = Qty{10}, .arrival_time = Timestamp{10ns}}),
              ModifyResult::UnknownOrderId);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderRejected{.seq = SeqNum{2}, .operation = Operation::Modify, .id = OrderId{99},
                      .reason = ModifyResult::UnknownOrderId, .last = true},
        OrderRejected{.seq = SeqNum{3}, .operation = Operation::Modify, .id = no_order_id,
                      .reason = ModifyResult::UnknownOrderId, .last = true}
    ));
    EXPECT_EQ(book.depth_at(Side::Buy, Price{18742}), Qty{100});
    expect_sound_book();
}

// A zero quantity is refused before the order is touched: it keeps its place and its time. (Other
// engines lost the order when a check failed after it had already been taken out.)
TEST_F(ModifyBook, ZeroQuantityIsRejectedAndTheOrderStaysWhereItWas) {
    rest(OrderId{1}, Side::Buy, Price{18742}, Qty{100}, Timestamp{1ns});
    rest(OrderId{2}, Side::Buy, Price{18742}, Qty{50}, Timestamp{2ns});

    EXPECT_EQ(book.modify_order({.id = OrderId{1}, .owner = test_owner, .price = Price{18743},
                                 .total_qty = Qty{0}, .arrival_time = Timestamp{9ns}}),
              ModifyResult::ZeroQuantity);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderRejected{.seq = SeqNum{3}, .operation = Operation::Modify, .id = OrderId{1},
                      .reason = ModifyResult::ZeroQuantity, .last = true}
    ));
    EXPECT_EQ(book.queue_ahead(OrderId{1}), Qty{0});
    EXPECT_EQ(book.find_order(OrderId{1})->arrival_time, Timestamp{1ns});
    EXPECT_EQ(book.depth_at(Side::Buy, Price{18742}), Qty{150});
    expect_sound_book();
}

// An order that has already traded away is no longer resting, so a modify of it is refused, not
// quietly accepted. (Several engines in the R0130 benchmark accepted it or crashed on it.)
TEST_F(ModifyBook, FilledOrderCannotBeModified) {
    rest(OrderId{7}, Side::Sell, Price{18745}, Qty{30}, Timestamp{1ns});
    ASSERT_EQ(book.submit_order({.id = OrderId{3}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{18745}, .total_qty = Qty{30},
                                 .arrival_time = Timestamp{2ns}}),
              SubmitResult::Filled);
    recorder.events.clear();

    EXPECT_EQ(book.modify_order({.id = OrderId{7}, .owner = test_owner, .price = Price{18746},
                                 .total_qty = Qty{30}, .arrival_time = Timestamp{9ns}}),
              ModifyResult::UnknownOrderId);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderRejected{.seq = SeqNum{6}, .operation = Operation::Modify, .id = OrderId{7},
                      .reason = ModifyResult::UnknownOrderId, .last = true}
    ));
    EXPECT_EQ(book.best_ask(), std::nullopt);
    expect_sound_book();
}

TEST_F(ModifyBook, CancelledOrderCannotBeModified) {
    rest(OrderId{1}, Side::Buy, Price{18742}, Qty{100}, Timestamp{1ns});
    ASSERT_EQ(book.cancel_order({.id = OrderId{1}, .owner = test_owner}), CancelResult::Cancelled);
    recorder.events.clear();

    EXPECT_EQ(book.modify_order({.id = OrderId{1}, .owner = test_owner, .price = Price{18742},
                                 .total_qty = Qty{50}, .arrival_time = Timestamp{9ns}}),
              ModifyResult::UnknownOrderId);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderRejected{.seq = SeqNum{3}, .operation = Operation::Modify, .id = OrderId{1},
                      .reason = ModifyResult::UnknownOrderId, .last = true}
    ));
    EXPECT_EQ(book.best_bid(), std::nullopt);
    expect_sound_book();
}

// ---------- The book stays consistent afterwards ----------

// After a crossing modify the order is found under its id, can be modified again and cancelled.
// (CppTrader once lost track of an order here by using its old position after matching.)
// A modify's quantity is the order's total: 30 have traded, so a total of 45 leaves 15 open.
TEST_F(ModifyBook, OrderLeftByACrossingModifyCanBeModifiedAgainAndCancelled) {
    rest(OrderId{1}, Side::Buy, Price{18742}, Qty{50}, Timestamp{1ns});
    rest(OrderId{7}, Side::Sell, Price{18745}, Qty{30}, Timestamp{2ns});
    ASSERT_EQ(book.modify_order({.id = OrderId{1}, .owner = test_owner, .price = Price{18745},
                                 .total_qty = Qty{50}, .arrival_time = Timestamp{9ns}}),
              ModifyResult::PartiallyFilled);

    EXPECT_EQ(book.modify_order({.id = OrderId{1}, .owner = test_owner, .price = Price{18745},
                                 .total_qty = Qty{45}, .arrival_time = Timestamp{10ns}}),
              ModifyResult::KeptPriority);
    EXPECT_EQ(book.depth_at(Side::Buy, Price{18745}), Qty{15});
    expect_sound_book();

    EXPECT_EQ(book.cancel_order({.id = OrderId{1}, .owner = test_owner}), CancelResult::Cancelled);
    EXPECT_EQ(book.best_bid(), std::nullopt);
    EXPECT_FALSE(book.find_order(OrderId{1}).has_value());
    expect_sound_book();
}
