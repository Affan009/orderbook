// In-flight mitigation: every order counts what it has traded (`executed`), and a trader's modify
// gives the order's new total, so what has already traded counts against it.
//
// Every expected value below is worked by hand from these rules:
// - every fill adds to executed: a maker traded against, the incoming order's own fills, and a
//   feed's execution (printable or not). Reductions and cancels do not.
// - an order that rests what is left of a submit or a crossing modify rests with its executed
//   so far; a modify keeps executed; apply_add and apply_replace (a new id) start at 0.
// - a modify's open quantity = new total - executed. At or below 0: the order is cancelled
//   (OrderModified with 0 open, then OrderRemoved with reason Modified). Otherwise the open
//   quantity is compared with what rests to keep or lose priority, as in modify_test.cpp.
// - a total of 0 is still refused: cancel_order is the way to cancel.

#include <chrono>
#include <optional>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "orderbook/book/order_book.hpp"
#include "test_utils.hpp"

using namespace std::chrono_literals;
using namespace orderbook::core;
using orderbook::book::ApplyExecuteResult;
using orderbook::book::ApplyModifyResult;
using orderbook::book::ApplyReduceResult;
using orderbook::book::ApplyReplaceResult;
using orderbook::book::ModifyResult;
using orderbook::book::Operation;
using orderbook::book::OrderAdded;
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
class InFlightBook : public test_utils::MatchingBook {
protected:
    // A buyer takes `total_qty` from the best ask at `price`, through submit; its events are
    // forgotten.
    void buy(OrderId id, Price price, Qty total_qty, Timestamp time) {
        ASSERT_EQ(book.submit_order({.id = id, .owner = test_owner, .side = Side::Buy,
                                     .price = price, .total_qty = total_qty, .arrival_time = time}),
                  SubmitResult::Filled);
        recorder.events.clear();
    }

    Qty executed(OrderId id) const { return book.find_order(id)->executed_qty; }
    Qty open(OrderId id) const { return book.find_order(id)->open_qty; }
};

// ---------- Counting executed ----------

TEST_F(InFlightBook, NewOrdersStartWithNothingExecuted) {
    rest(OrderId{7}, Side::Sell, Price{18745}, Qty{100}, Timestamp{1ns});
    ASSERT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{18742}, .total_qty = Qty{50},
                                 .arrival_time = Timestamp{2ns}}),
              SubmitResult::Rested);

    EXPECT_EQ(executed(OrderId{7}), Qty{0});
    EXPECT_EQ(executed(OrderId{1}), Qty{0});
}

// A maker traded against twice: 30, then 20. Each fill adds.
TEST_F(InFlightBook, FillsAgainstAMakerAddUp) {
    rest(OrderId{7}, Side::Sell, Price{18745}, Qty{100}, Timestamp{1ns});

    buy(OrderId{3}, Price{18745}, Qty{30}, Timestamp{2ns});
    buy(OrderId{4}, Price{18745}, Qty{20}, Timestamp{3ns});

    EXPECT_EQ(open(OrderId{7}), Qty{50});
    EXPECT_EQ(executed(OrderId{7}), Qty{50});
}

// A buy of 50 takes the 30 on offer and rests 20: it rests having already traded 30.
TEST_F(InFlightBook, AnIncomingOrderRestsWithWhatItAlreadyTraded) {
    rest(OrderId{7}, Side::Sell, Price{18745}, Qty{30}, Timestamp{1ns});

    ASSERT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{18745}, .total_qty = Qty{50},
                                 .arrival_time = Timestamp{2ns}}),
              SubmitResult::PartiallyFilled);

    EXPECT_EQ(open(OrderId{1}), Qty{20});
    EXPECT_EQ(executed(OrderId{1}), Qty{30});
}

// A feed's execution is a fill too, printable or not.
TEST_F(InFlightBook, FeedExecutionsCount) {
    rest(OrderId{7}, Side::Sell, Price{18745}, Qty{100}, Timestamp{1ns});

    ASSERT_EQ(book.apply_execute(OrderId{7}, Qty{30}, TradeId{501}, std::nullopt, true),
              ApplyExecuteResult::PartiallyFilled);
    ASSERT_EQ(book.apply_execute(OrderId{7}, Qty{20}, TradeId{502}, Price{18744}, false),
              ApplyExecuteResult::PartiallyFilled);

    EXPECT_EQ(open(OrderId{7}), Qty{50});
    EXPECT_EQ(executed(OrderId{7}), Qty{50});
}

// Taking quantity off is not trading it: a feed's reduction and a trader's smaller modify leave
// executed alone.
TEST_F(InFlightBook, ReductionsDoNotCount) {
    rest(OrderId{7}, Side::Sell, Price{18745}, Qty{100}, Timestamp{1ns});

    ASSERT_EQ(book.apply_reduce(OrderId{7}, Qty{30}), ApplyReduceResult::Reduced);
    ASSERT_EQ(book.modify_order({.id = OrderId{7}, .owner = test_owner, .price = Price{18745},
                                 .total_qty = Qty{50}, .arrival_time = Timestamp{9ns}}),
              ModifyResult::KeptPriority);

    EXPECT_EQ(open(OrderId{7}), Qty{50});
    EXPECT_EQ(executed(OrderId{7}), Qty{0});
}

// Ask 7: 100, of which 40 traded. A modify to a new price with the same total (100) leaves 60
// open; the order loses priority but keeps its count.
TEST_F(InFlightBook, ATraderModifyKeepsExecuted) {
    rest(OrderId{7}, Side::Sell, Price{18745}, Qty{100}, Timestamp{1ns});
    buy(OrderId{3}, Price{18745}, Qty{40}, Timestamp{2ns});

    ASSERT_EQ(book.modify_order({.id = OrderId{7}, .owner = test_owner, .price = Price{18746},
                                 .total_qty = Qty{100}, .arrival_time = Timestamp{9ns}}),
              ModifyResult::LostPriority);

    EXPECT_EQ(book.find_order(OrderId{7})->price, Price{18746});
    EXPECT_EQ(open(OrderId{7}), Qty{60});
    EXPECT_EQ(executed(OrderId{7}), Qty{40});
}

// A feed's modify reports the open quantity (the venue already applied its own rule); the order
// is the same order, so its count stays.
TEST_F(InFlightBook, AFeedModifyKeepsExecuted) {
    rest(OrderId{7}, Side::Sell, Price{18745}, Qty{100}, Timestamp{1ns});
    buy(OrderId{3}, Price{18745}, Qty{40}, Timestamp{2ns});

    ASSERT_EQ(book.apply_modify(OrderId{7}, Price{18746}, Qty{80}, Timestamp{9ns}),
              ApplyModifyResult::Modified);

    EXPECT_EQ(open(OrderId{7}), Qty{80});
    EXPECT_EQ(executed(OrderId{7}), Qty{40});
}

// A feed's replace gives the order a new id: a new order, so its count starts again.
TEST_F(InFlightBook, AFeedReplaceStartsANewCount) {
    rest(OrderId{7}, Side::Sell, Price{18745}, Qty{100}, Timestamp{1ns});
    buy(OrderId{3}, Price{18745}, Qty{40}, Timestamp{2ns});

    ASSERT_EQ(book.apply_replace(OrderId{7}, OrderId{8}, Price{18746}, Qty{60}, Timestamp{9ns}),
              ApplyReplaceResult::Replaced);

    EXPECT_EQ(open(OrderId{8}), Qty{60});
    EXPECT_EQ(executed(OrderId{8}), Qty{0});
}

// Bid 1: 100, of which 40 traded (60 open). It moves up to 18745 with the same total: its 60 open
// buy all 30 of ask 7, and 30 rest. Executed is the old 40 plus the new 30.
TEST_F(InFlightBook, ACrossingModifyAddsItsNewFillsToTheOldOnes) {
    rest(OrderId{1}, Side::Buy, Price{18742}, Qty{100}, Timestamp{1ns});
    ASSERT_EQ(book.submit_order({.id = OrderId{5}, .owner = test_owner, .side = Side::Sell,
                                 .price = Price{18742}, .total_qty = Qty{40},
                                 .arrival_time = Timestamp{2ns}}),
              SubmitResult::Filled);
    rest(OrderId{7}, Side::Sell, Price{18745}, Qty{30}, Timestamp{3ns});

    EXPECT_EQ(book.modify_order({.id = OrderId{1}, .owner = test_owner, .price = Price{18745},
                                 .total_qty = Qty{100}, .arrival_time = Timestamp{9ns}}),
              ModifyResult::PartiallyFilled);

    // Setup used seq 1 (rest), 2-5 (the sell: accepted, trade 1, reduced, ended), 6 (rest).
    EXPECT_THAT(recorder.events, ElementsAre(
        OrderModified{.seq = SeqNum{7}, .id = OrderId{1}, .price = Price{18745},
                      .open_qty = Qty{60}, .arrival_time = Timestamp{9ns}, .side = Side::Buy,
                      .last = false},
        OrderRemoved{.seq = SeqNum{8}, .id = OrderId{1}, .side = Side::Buy, .price = Price{18742},
                     .open_qty = Qty{60}, .reason = RemoveReason::Modified, .last = false},
        Trade{.seq = SeqNum{9}, .trade_id = TradeId{2}, .maker_id = OrderId{7},
              .taker_id = OrderId{1}, .price = Price{18745}, .qty = Qty{30},
              .aggressor = Side::Buy, .last = false},
        OrderRemoved{.seq = SeqNum{10}, .id = OrderId{7}, .side = Side::Sell, .price = Price{18745},
                     .open_qty = Qty{30}, .reason = RemoveReason::Filled, .last = false},
        OrderAdded{.seq = SeqNum{11}, .id = OrderId{1}, .side = Side::Buy, .price = Price{18745},
                   .open_qty = Qty{30}, .last = true}
    ));
    EXPECT_EQ(open(OrderId{1}), Qty{30});
    EXPECT_EQ(executed(OrderId{1}), Qty{70});
    expect_sound_book();
}

// ---------- A modify after a fill: the trader's total counts what already traded ----------
// Each test: ask 7 offers 10 @18745; while a modify is on its way, a buyer takes 4 (6 open).
// Setup seq: 1 (rest 7), then the buy: 2 accepted, 3 trade, 4 reduced, 5 ended.

// The trader wants to sell 7 in all. 4 have sold, so 3 stay open: total 7, never more. Smaller
// than the 6 resting, so the order keeps its priority.
TEST_F(InFlightBook, ModifyAfterAFillLeavesTheTotalMinusWhatTraded) {
    rest(OrderId{7}, Side::Sell, Price{18745}, Qty{10}, Timestamp{1ns});
    buy(OrderId{3}, Price{18745}, Qty{4}, Timestamp{2ns});

    EXPECT_EQ(book.modify_order({.id = OrderId{7}, .owner = test_owner, .price = Price{18745},
                                 .total_qty = Qty{7}, .arrival_time = Timestamp{9ns}}),
              ModifyResult::KeptPriority);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderModified{.seq = SeqNum{6}, .id = OrderId{7}, .price = Price{18745}, .open_qty = Qty{3},
                      .arrival_time = Timestamp{9ns}, .side = Side::Sell, .last = false},
        OrderReduced{.seq = SeqNum{7}, .id = OrderId{7}, .side = Side::Sell, .price = Price{18745},
                     .open_qty = Qty{3}, .by = Qty{3},
                     .reason = ReduceReason::Modified, .last = true}
    ));
    EXPECT_EQ(open(OrderId{7}), Qty{3});
    EXPECT_EQ(executed(OrderId{7}), Qty{4});
    expect_sound_book();
}

// The same total as before (10): 6 open, as now. Nothing changes.
TEST_F(InFlightBook, ModifyToTheSameTotalAfterAFillChangesNothing) {
    rest(OrderId{7}, Side::Sell, Price{18745}, Qty{10}, Timestamp{1ns});
    buy(OrderId{3}, Price{18745}, Qty{4}, Timestamp{2ns});

    EXPECT_EQ(book.modify_order({.id = OrderId{7}, .owner = test_owner, .price = Price{18745},
                                 .total_qty = Qty{10}, .arrival_time = Timestamp{9ns}}),
              ModifyResult::Unchanged);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderModified{.seq = SeqNum{6}, .id = OrderId{7}, .price = Price{18745}, .open_qty = Qty{6},
                      .arrival_time = Timestamp{9ns}, .side = Side::Sell, .last = true}
    ));
    EXPECT_EQ(open(OrderId{7}), Qty{6});
    expect_sound_book();
}

// A total of 12: 8 open, more than the 6 resting, so the order goes behind ask 8.
TEST_F(InFlightBook, LargerTotalAfterAFillLosesPriority) {
    rest(OrderId{7}, Side::Sell, Price{18745}, Qty{10}, Timestamp{1ns});
    rest(OrderId{8}, Side::Sell, Price{18745}, Qty{5}, Timestamp{2ns});
    buy(OrderId{3}, Price{18745}, Qty{4}, Timestamp{3ns});

    EXPECT_EQ(book.modify_order({.id = OrderId{7}, .owner = test_owner, .price = Price{18745},
                                 .total_qty = Qty{12}, .arrival_time = Timestamp{9ns}}),
              ModifyResult::LostPriority);

    // Setup seq: 1, 2 (rests), then the buy: 3 accepted, 4 trade, 5 reduced, 6 ended.
    EXPECT_THAT(recorder.events, ElementsAre(
        OrderModified{.seq = SeqNum{7}, .id = OrderId{7}, .price = Price{18745}, .open_qty = Qty{8},
                      .arrival_time = Timestamp{9ns}, .side = Side::Sell, .last = false},
        OrderRemoved{.seq = SeqNum{8}, .id = OrderId{7}, .side = Side::Sell, .price = Price{18745},
                     .open_qty = Qty{6}, .reason = RemoveReason::Modified, .last = false},
        OrderAdded{.seq = SeqNum{9}, .id = OrderId{7}, .side = Side::Sell, .price = Price{18745},
                   .open_qty = Qty{8}, .last = true}
    ));
    EXPECT_EQ(book.queue_ahead(OrderId{7}), Qty{5});
    EXPECT_EQ(executed(OrderId{7}), Qty{4});
    expect_sound_book();
}

// The trader wants to sell only 3 in all, but 4 have already sold. Nothing may stay open: the
// rest is cancelled. The modify was accepted, so it is not a rejection.
TEST_F(InFlightBook, TotalBelowWhatTradedCancelsTheRest) {
    rest(OrderId{7}, Side::Sell, Price{18745}, Qty{10}, Timestamp{1ns});
    buy(OrderId{3}, Price{18745}, Qty{4}, Timestamp{2ns});

    EXPECT_EQ(book.modify_order({.id = OrderId{7}, .owner = test_owner, .price = Price{18745},
                                 .total_qty = Qty{3}, .arrival_time = Timestamp{9ns}}),
              ModifyResult::Cancelled);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderModified{.seq = SeqNum{6}, .id = OrderId{7}, .price = Price{18745}, .open_qty = Qty{0},
                      .arrival_time = Timestamp{9ns}, .side = Side::Sell, .last = false},
        OrderRemoved{.seq = SeqNum{7}, .id = OrderId{7}, .side = Side::Sell, .price = Price{18745},
                     .open_qty = Qty{6}, .reason = RemoveReason::Modified, .last = true}
    ));
    EXPECT_FALSE(book.find_order(OrderId{7}).has_value());
    EXPECT_EQ(book.best_ask(), std::nullopt);
    expect_sound_book();
}

// The boundary: a total equal to what traded (4) also leaves nothing open.
TEST_F(InFlightBook, TotalEqualToWhatTradedCancelsTheRest) {
    rest(OrderId{7}, Side::Sell, Price{18745}, Qty{10}, Timestamp{1ns});
    buy(OrderId{3}, Price{18745}, Qty{4}, Timestamp{2ns});

    EXPECT_EQ(book.modify_order({.id = OrderId{7}, .owner = test_owner, .price = Price{18745},
                                 .total_qty = Qty{4}, .arrival_time = Timestamp{9ns}}),
              ModifyResult::Cancelled);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderModified{.seq = SeqNum{6}, .id = OrderId{7}, .price = Price{18745}, .open_qty = Qty{0},
                      .arrival_time = Timestamp{9ns}, .side = Side::Sell, .last = false},
        OrderRemoved{.seq = SeqNum{7}, .id = OrderId{7}, .side = Side::Sell, .price = Price{18745},
                     .open_qty = Qty{6}, .reason = RemoveReason::Modified, .last = true}
    ));
    EXPECT_FALSE(book.find_order(OrderId{7}).has_value());
    expect_sound_book();
}

// A cancelled modify never trades, even when its new price would cross: bid 1 at 18744 is left
// alone.
TEST_F(InFlightBook, ACancellingModifyDoesNotTradeAtItsNewPrice) {
    rest(OrderId{7}, Side::Sell, Price{18745}, Qty{10}, Timestamp{1ns});
    buy(OrderId{3}, Price{18745}, Qty{4}, Timestamp{2ns});
    rest(OrderId{1}, Side::Buy, Price{18744}, Qty{10}, Timestamp{3ns});

    EXPECT_EQ(book.modify_order({.id = OrderId{7}, .owner = test_owner, .price = Price{18744},
                                 .total_qty = Qty{4}, .arrival_time = Timestamp{9ns}}),
              ModifyResult::Cancelled);

    // Setup seq: 1 (rest 7), 2-5 (the buy), 6 (rest 1).
    EXPECT_THAT(recorder.events, ElementsAre(
        OrderModified{.seq = SeqNum{7}, .id = OrderId{7}, .price = Price{18744}, .open_qty = Qty{0},
                      .arrival_time = Timestamp{9ns}, .side = Side::Sell, .last = false},
        OrderRemoved{.seq = SeqNum{8}, .id = OrderId{7}, .side = Side::Sell, .price = Price{18745},
                     .open_qty = Qty{6}, .reason = RemoveReason::Modified, .last = true}
    ));
    EXPECT_EQ(book.depth_at(Side::Buy, Price{18744}), Qty{10});
    EXPECT_EQ(executed(OrderId{1}), Qty{0});
    expect_sound_book();
}

// A total of 0 is refused, not treated as a cancel (OUCH: the quantity "Must be greater than
// zero"). The order stays exactly as it was.
TEST_F(InFlightBook, ZeroTotalIsStillRefused) {
    rest(OrderId{7}, Side::Sell, Price{18745}, Qty{10}, Timestamp{1ns});
    buy(OrderId{3}, Price{18745}, Qty{4}, Timestamp{2ns});

    EXPECT_EQ(book.modify_order({.id = OrderId{7}, .owner = test_owner, .price = Price{18745},
                                 .total_qty = Qty{0}, .arrival_time = Timestamp{9ns}}),
              ModifyResult::ZeroQuantity);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderRejected{.seq = SeqNum{6}, .operation = Operation::Modify, .id = OrderId{7},
                      .reason = ModifyResult::ZeroQuantity, .last = true}
    ));
    EXPECT_EQ(open(OrderId{7}), Qty{6});
    EXPECT_EQ(executed(OrderId{7}), Qty{4});
    expect_sound_book();
}
