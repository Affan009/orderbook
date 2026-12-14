// submit_order, the matcher's entry point.
// One taker meets at most one maker here; several makers and levels are in sweep_test.cpp.
//
// Every expected event list below is worked by hand from these rules:
// - a submit that is refused sends only OrderRejected (nothing was accepted, nothing changed);
// - otherwise: OrderAccepted (the whole request), then for the one maker touched a Trade at the
//   maker's price followed by the maker's book change (OrderRemoved or OrderReduced, reason
//   Filled), then the taker's final event: OrderAdded if a remainder rests, OrderEnded if not;
// - sequence numbers run on from the setup orders with no gap; only the final event has
//   last = true.

#include <chrono>
#include <optional>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "orderbook/book/order_book.hpp"
#include "test_utils.hpp"

using namespace std::chrono_literals;
using namespace orderbook::core;
using orderbook::book::ApplyAddResult;
using orderbook::book::ApplyCancelResult;
using orderbook::book::EndReason;
using orderbook::book::Operation;
using orderbook::book::OrderAccepted;
using orderbook::book::OrderAdded;
using orderbook::book::OrderBook;
using orderbook::book::OrderEnded;
using orderbook::book::OrderReduced;
using orderbook::book::OrderRejected;
using orderbook::book::OrderRemoved;
using orderbook::book::ReduceReason;
using orderbook::book::RemoveReason;
using orderbook::book::SubmitResult;
using orderbook::book::Trade;
using test_utils::RecordingListener;

// Named one by one rather than `using namespace ::testing`: GoogleMock has matchers called A and An
// and many more short names that would collide with ours.
using ::testing::_;
using ::testing::AllOf;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::Field;
using ::testing::Not;
using ::testing::VariantWith;
using test_utils::test_owner;

// ---------- Shared setup ----------
// rest() and expect_sound_book() live in test_utils::MatchingBook, shared with sweep_test.cpp.
class SubmitBook : public test_utils::MatchingBook {};

// ---------- No cross: the order rests ----------

// Nothing to trade against: accepted, then added to the book.
TEST_F(SubmitBook, BuyIntoAnEmptyBookRests) {
    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{18742}, .total_qty = Qty{100},
                                 .arrival_time = Timestamp{1ns}}),
              SubmitResult::Rested);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderAccepted{.seq = SeqNum{1}, .id = OrderId{1}, .price = Price{18742},
                      .total_qty = Qty{100}, .arrival_time = Timestamp{1ns}, .side = Side::Buy,
                      .last = false},
        OrderAdded{.seq = SeqNum{2}, .id = OrderId{1}, .side = Side::Buy, .price = Price{18742},
                   .open_qty = Qty{100}, .last = true}
    ));
    EXPECT_EQ(book.best_bid(), Price{18742});
    expect_sound_book();
}

// The request's arrival time is stored with the order.
TEST_F(SubmitBook, TheRestingOrderKeepsTheRequestsArrivalTime) {
    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{18746}, .total_qty = Qty{120},
                                 .arrival_time = Timestamp{2ns}}),
              SubmitResult::Rested);

    EXPECT_EQ(book.find_order(OrderId{1}).value().arrival_time, Timestamp{2ns});
}

// 18744 is below the best ask 18745: no trade, the buy rests and the ask is untouched.
TEST_F(SubmitBook, BuyBelowTheAskRests) {
    rest(OrderId{10}, Side::Sell, Price{18745}, Qty{75}, Timestamp{1ns});

    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{18744}, .total_qty = Qty{100},
                                 .arrival_time = Timestamp{2ns}}),
              SubmitResult::Rested);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderAccepted{.seq = SeqNum{2}, .id = OrderId{1}, .price = Price{18744},
                      .total_qty = Qty{100}, .arrival_time = Timestamp{2ns}, .side = Side::Buy,
                      .last = false},
        OrderAdded{.seq = SeqNum{3}, .id = OrderId{1}, .side = Side::Buy, .price = Price{18744},
                   .open_qty = Qty{100}, .last = true}
    ));
    EXPECT_EQ(book.best_bid(), Price{18744});
    EXPECT_EQ(book.depth_at(Side::Sell, Price{18745}), Qty{75});
    expect_sound_book();
}

// Mirror: 18743 is above the best bid 18742, so the sell rests.
TEST_F(SubmitBook, SellAboveTheBidRests) {
    rest(OrderId{10}, Side::Buy, Price{18742}, Qty{100}, Timestamp{1ns});

    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Sell,
                                 .price = Price{18743}, .total_qty = Qty{60},
                                 .arrival_time = Timestamp{2ns}}),
              SubmitResult::Rested);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderAccepted{.seq = SeqNum{2}, .id = OrderId{1}, .price = Price{18743},
                      .total_qty = Qty{60}, .arrival_time = Timestamp{2ns}, .side = Side::Sell,
                      .last = false},
        OrderAdded{.seq = SeqNum{3}, .id = OrderId{1}, .side = Side::Sell, .price = Price{18743},
                   .open_qty = Qty{60}, .last = true}
    ));
    EXPECT_EQ(book.best_ask(), Price{18743});
    EXPECT_EQ(book.depth_at(Side::Buy, Price{18742}), Qty{100});
    expect_sound_book();
}

// An order only matches the other side: a buy at the same price as a resting buy joins the queue
// behind it (100 ahead) and nothing trades.
TEST_F(SubmitBook, BuyNeverTradesWithAnotherBuy) {
    rest(OrderId{10}, Side::Buy, Price{18742}, Qty{100}, Timestamp{1ns});

    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{18742}, .total_qty = Qty{50},
                                 .arrival_time = Timestamp{2ns}}),
              SubmitResult::Rested);

    EXPECT_THAT(recorder.events, Not(Contains(VariantWith<Trade>(_))));
    EXPECT_EQ(book.queue_ahead(OrderId{1}), Qty{100});
    expect_sound_book();
}

// ---------- Exact cross (Donadio ch. 3): same price, same quantity ----------

// Both orders are used up: the maker leaves the book (Removed, Filled) and the taker ends without
// ever resting (Ended, 0 left, Filled). The book is empty afterwards.
TEST_F(SubmitBook, BuyAtTheAskForTheSameQuantityFillsBoth) {
    rest(OrderId{10}, Side::Sell, Price{18745}, Qty{75}, Timestamp{1ns});

    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{18745}, .total_qty = Qty{75},
                                 .arrival_time = Timestamp{2ns}}),
              SubmitResult::Filled);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderAccepted{.seq = SeqNum{2}, .id = OrderId{1}, .price = Price{18745},
                      .total_qty = Qty{75}, .arrival_time = Timestamp{2ns}, .side = Side::Buy,
                      .last = false},
        Trade{.seq = SeqNum{3}, .trade_id = TradeId{1}, .maker_id = OrderId{10},
              .taker_id = OrderId{1}, .price = Price{18745}, .qty = Qty{75},
              .aggressor = Side::Buy, .last = false},
        OrderRemoved{.seq = SeqNum{4}, .id = OrderId{10}, .side = Side::Sell,
                     .price = Price{18745}, .open_qty = Qty{75}, .reason = RemoveReason::Filled,
                     .last = false},
        OrderEnded{.seq = SeqNum{5}, .id = OrderId{1}, .unfilled_qty = Qty{0},
                   .reason = EndReason::Filled, .last = true}
    ));
    EXPECT_FALSE(book.best_bid().has_value());
    EXPECT_FALSE(book.best_ask().has_value());
    EXPECT_FALSE(book.find_order(OrderId{1}).has_value());
    EXPECT_FALSE(book.find_order(OrderId{10}).has_value());
    expect_sound_book();
}

// Mirror: a sell at the bid for the same quantity. The aggressor is now Sell.
TEST_F(SubmitBook, SellAtTheBidForTheSameQuantityFillsBoth) {
    rest(OrderId{10}, Side::Buy, Price{18742}, Qty{100}, Timestamp{1ns});

    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Sell,
                                 .price = Price{18742}, .total_qty = Qty{100},
                                 .arrival_time = Timestamp{2ns}}),
              SubmitResult::Filled);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderAccepted{.seq = SeqNum{2}, .id = OrderId{1}, .price = Price{18742},
                      .total_qty = Qty{100}, .arrival_time = Timestamp{2ns}, .side = Side::Sell,
                      .last = false},
        Trade{.seq = SeqNum{3}, .trade_id = TradeId{1}, .maker_id = OrderId{10},
              .taker_id = OrderId{1}, .price = Price{18742}, .qty = Qty{100},
              .aggressor = Side::Sell, .last = false},
        OrderRemoved{.seq = SeqNum{4}, .id = OrderId{10}, .side = Side::Buy,
                     .price = Price{18742}, .open_qty = Qty{100}, .reason = RemoveReason::Filled,
                     .last = false},
        OrderEnded{.seq = SeqNum{5}, .id = OrderId{1}, .unfilled_qty = Qty{0},
                   .reason = EndReason::Filled, .last = true}
    ));
    EXPECT_FALSE(book.best_bid().has_value());
    EXPECT_FALSE(book.best_ask().has_value());
    expect_sound_book();
}

// ---------- Price improvement (Donadio ch. 3): trade at the maker's price ----------

// The buyer was willing to pay 18748 but the seller asked 18745: the trade happens at 18745.
// OrderAccepted still carries the buyer's limit, 18748 (it reports the request as sent).
TEST_F(SubmitBook, BuyAboveTheAskTradesAtTheAskPrice) {
    rest(OrderId{10}, Side::Sell, Price{18745}, Qty{75}, Timestamp{1ns});

    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{18748}, .total_qty = Qty{75},
                                 .arrival_time = Timestamp{2ns}}),
              SubmitResult::Filled);

    // The one fact this test is about, checked on its own so a failure names it:
    EXPECT_THAT(recorder.events,
                Contains(VariantWith<Trade>(Field("price", &Trade::price, Price{18745}))));
    // And the whole sequence:
    EXPECT_THAT(recorder.events, ElementsAre(
        OrderAccepted{.seq = SeqNum{2}, .id = OrderId{1}, .price = Price{18748},
                      .total_qty = Qty{75}, .arrival_time = Timestamp{2ns}, .side = Side::Buy,
                      .last = false},
        Trade{.seq = SeqNum{3}, .trade_id = TradeId{1}, .maker_id = OrderId{10},
              .taker_id = OrderId{1}, .price = Price{18745}, .qty = Qty{75},
              .aggressor = Side::Buy, .last = false},
        OrderRemoved{.seq = SeqNum{4}, .id = OrderId{10}, .side = Side::Sell,
                     .price = Price{18745}, .open_qty = Qty{75}, .reason = RemoveReason::Filled,
                     .last = false},
        OrderEnded{.seq = SeqNum{5}, .id = OrderId{1}, .unfilled_qty = Qty{0},
                   .reason = EndReason::Filled, .last = true}
    ));
    EXPECT_EQ(book.depth_at(Side::Buy, Price{18748}), Qty{0});
    expect_sound_book();
}

// Mirror: the seller would accept 18739 but the buyer bid 18742, so the trade is at 18742.
TEST_F(SubmitBook, SellBelowTheBidTradesAtTheBidPrice) {
    rest(OrderId{10}, Side::Buy, Price{18742}, Qty{100}, Timestamp{1ns});

    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Sell,
                                 .price = Price{18739}, .total_qty = Qty{100},
                                 .arrival_time = Timestamp{2ns}}),
              SubmitResult::Filled);

    EXPECT_THAT(recorder.events,
                Contains(VariantWith<Trade>(Field("price", &Trade::price, Price{18742}))));
    EXPECT_THAT(recorder.events, ElementsAre(
        OrderAccepted{.seq = SeqNum{2}, .id = OrderId{1}, .price = Price{18739},
                      .total_qty = Qty{100}, .arrival_time = Timestamp{2ns}, .side = Side::Sell,
                      .last = false},
        Trade{.seq = SeqNum{3}, .trade_id = TradeId{1}, .maker_id = OrderId{10},
              .taker_id = OrderId{1}, .price = Price{18742}, .qty = Qty{100},
              .aggressor = Side::Sell, .last = false},
        OrderRemoved{.seq = SeqNum{4}, .id = OrderId{10}, .side = Side::Buy,
                     .price = Price{18742}, .open_qty = Qty{100}, .reason = RemoveReason::Filled,
                     .last = false},
        OrderEnded{.seq = SeqNum{5}, .id = OrderId{1}, .unfilled_qty = Qty{0},
                   .reason = EndReason::Filled, .last = true}
    ));
    EXPECT_EQ(book.depth_at(Side::Sell, Price{18739}), Qty{0});
    expect_sound_book();
}

// ---------- Taker smaller than the maker: the maker is reduced and keeps its place ----------

// Two asks at 18745: id 10 (75, first) and id 11 (20). A buy of 30 trades with id 10, the front
// of the queue. 75 - 30 = 45 remain, id 10 stays in front (0 ahead of it), id 11 has 45 ahead.
// Depth at 18745: 95 - 30 = 65.
TEST_F(SubmitBook, SmallerBuyReducesTheFrontAskAndItKeepsItsPlace) {
    rest(OrderId{10}, Side::Sell, Price{18745}, Qty{75}, Timestamp{1ns});
    rest(OrderId{11}, Side::Sell, Price{18745}, Qty{20}, Timestamp{2ns});

    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{18745}, .total_qty = Qty{30},
                                 .arrival_time = Timestamp{3ns}}),
              SubmitResult::Filled);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderAccepted{.seq = SeqNum{3}, .id = OrderId{1}, .price = Price{18745},
                      .total_qty = Qty{30}, .arrival_time = Timestamp{3ns}, .side = Side::Buy,
                      .last = false},
        Trade{.seq = SeqNum{4}, .trade_id = TradeId{1}, .maker_id = OrderId{10},
              .taker_id = OrderId{1}, .price = Price{18745}, .qty = Qty{30},
              .aggressor = Side::Buy, .last = false},
        OrderReduced{.seq = SeqNum{5}, .id = OrderId{10}, .side = Side::Sell,
                     .price = Price{18745}, .open_qty = Qty{45}, .by = Qty{30},
                     .reason = ReduceReason::Filled, .last = false},
        OrderEnded{.seq = SeqNum{6}, .id = OrderId{1}, .unfilled_qty = Qty{0},
                   .reason = EndReason::Filled, .last = true}
    ));
    EXPECT_EQ(book.queue_ahead(OrderId{10}), Qty{0});
    EXPECT_EQ(book.queue_ahead(OrderId{11}), Qty{45});
    EXPECT_EQ(book.depth_at(Side::Sell, Price{18745}), Qty{65});
    expect_sound_book();
}

// Mirror: two bids at 18742, id 10 (100, first) and id 11 (40). A sell of 30 trades with id 10,
// the front of the queue. 100 - 30 = 70 remain, id 10 stays in front, id 11 has 70 ahead.
// Depth at 18742: 140 - 30 = 110.
TEST_F(SubmitBook, SmallerSellReducesTheFrontBidAndItKeepsItsPlace) {
    rest(OrderId{10}, Side::Buy, Price{18742}, Qty{100}, Timestamp{1ns});
    rest(OrderId{11}, Side::Buy, Price{18742}, Qty{40}, Timestamp{2ns});

    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Sell,
                                 .price = Price{18742}, .total_qty = Qty{30},
                                 .arrival_time = Timestamp{3ns}}),
              SubmitResult::Filled);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderAccepted{.seq = SeqNum{3}, .id = OrderId{1}, .price = Price{18742},
                      .total_qty = Qty{30}, .arrival_time = Timestamp{3ns}, .side = Side::Sell,
                      .last = false},
        Trade{.seq = SeqNum{4}, .trade_id = TradeId{1}, .maker_id = OrderId{10},
              .taker_id = OrderId{1}, .price = Price{18742}, .qty = Qty{30},
              .aggressor = Side::Sell, .last = false},
        OrderReduced{.seq = SeqNum{5}, .id = OrderId{10}, .side = Side::Buy,
                     .price = Price{18742}, .open_qty = Qty{70}, .by = Qty{30},
                     .reason = ReduceReason::Filled, .last = false},
        OrderEnded{.seq = SeqNum{6}, .id = OrderId{1}, .unfilled_qty = Qty{0},
                   .reason = EndReason::Filled, .last = true}
    ));
    EXPECT_EQ(book.queue_ahead(OrderId{10}), Qty{0});
    EXPECT_EQ(book.queue_ahead(OrderId{11}), Qty{70});
    EXPECT_EQ(book.depth_at(Side::Buy, Price{18742}), Qty{110});
    expect_sound_book();
}

// ---------- Taker larger than the only maker: the remainder rests ----------

// One ask: id 10, 75 @18745. A buy of 120 @18746 takes all 75 at 18745, and the other 45 rest at
// the buy's own limit, 18746 (not at 18745, where it traded).
TEST_F(SubmitBook, LargerBuyTakesTheAskAndRestsTheRemainder) {
    rest(OrderId{10}, Side::Sell, Price{18745}, Qty{75}, Timestamp{1ns});

    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{18746}, .total_qty = Qty{120},
                                 .arrival_time = Timestamp{2ns}}),
              SubmitResult::PartiallyFilled);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderAccepted{.seq = SeqNum{2}, .id = OrderId{1}, .price = Price{18746},
                      .total_qty = Qty{120}, .arrival_time = Timestamp{2ns}, .side = Side::Buy,
                      .last = false},
        Trade{.seq = SeqNum{3}, .trade_id = TradeId{1}, .maker_id = OrderId{10},
              .taker_id = OrderId{1}, .price = Price{18745}, .qty = Qty{75},
              .aggressor = Side::Buy, .last = false},
        OrderRemoved{.seq = SeqNum{4}, .id = OrderId{10}, .side = Side::Sell,
                     .price = Price{18745}, .open_qty = Qty{75}, .reason = RemoveReason::Filled,
                     .last = false},
        OrderAdded{.seq = SeqNum{5}, .id = OrderId{1}, .side = Side::Buy, .price = Price{18746},
                   .open_qty = Qty{45}, .last = true}
    ));
    EXPECT_THAT(recorder.events, Not(Contains(VariantWith<OrderEnded>(_))));
    EXPECT_FALSE(book.best_ask().has_value());
    EXPECT_EQ(book.best_bid(), Price{18746});
    EXPECT_EQ(book.depth_at(Side::Buy, Price{18746}), Qty{45});
    expect_sound_book();
}

// Mirror of the test above: one bid, id 10, 100 @18742; a sell of 130 @18741 takes all 100 at
// 18742, and the other 30 rest at the sell's own limit, 18741 (not at 18742, where it traded).
TEST_F(SubmitBook, LargerSellTakesTheBidAndRestsTheRemainder) {
    rest(OrderId{10}, Side::Buy, Price{18742}, Qty{100}, Timestamp{1ns});

    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Sell,
                                 .price = Price{18741}, .total_qty = Qty{130},
                                 .arrival_time = Timestamp{2ns}}),
              SubmitResult::PartiallyFilled);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderAccepted{.seq = SeqNum{2}, .id = OrderId{1}, .price = Price{18741},
                      .total_qty = Qty{130}, .arrival_time = Timestamp{2ns}, .side = Side::Sell,
                      .last = false},
        Trade{.seq = SeqNum{3}, .trade_id = TradeId{1}, .maker_id = OrderId{10},
              .taker_id = OrderId{1}, .price = Price{18742}, .qty = Qty{100},
              .aggressor = Side::Sell, .last = false},
        OrderRemoved{.seq = SeqNum{4}, .id = OrderId{10}, .side = Side::Buy,
                     .price = Price{18742}, .open_qty = Qty{100}, .reason = RemoveReason::Filled,
                     .last = false},
        OrderAdded{.seq = SeqNum{5}, .id = OrderId{1}, .side = Side::Sell, .price = Price{18741},
                   .open_qty = Qty{30}, .last = true}
    ));
    // A taker that rests gets no OrderEnded: its final event comes later, when it leaves the book.
    EXPECT_THAT(recorder.events, Not(Contains(VariantWith<OrderEnded>(_))));
    EXPECT_FALSE(book.best_bid().has_value());
    EXPECT_EQ(book.best_ask(), Price{18741});
    EXPECT_EQ(book.depth_at(Side::Sell, Price{18741}), Qty{30});
    expect_sound_book();
}

// ---------- Which maker: best price first ----------

// Asks: id 10 at 18746 (arrived first), id 11 at 18745 (better). A buy of 50 @18746 could trade
// with either, but the better price wins over the earlier time: it trades with id 11 at 18745.
TEST_F(SubmitBook, BuyTradesWithTheLowestAskFirst) {
    rest(OrderId{10}, Side::Sell, Price{18746}, Qty{50}, Timestamp{1ns});
    rest(OrderId{11}, Side::Sell, Price{18745}, Qty{50}, Timestamp{2ns});

    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{18746}, .total_qty = Qty{50},
                                 .arrival_time = Timestamp{3ns}}),
              SubmitResult::Filled);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderAccepted{.seq = SeqNum{3}, .id = OrderId{1}, .price = Price{18746},
                      .total_qty = Qty{50}, .arrival_time = Timestamp{3ns}, .side = Side::Buy,
                      .last = false},
        Trade{.seq = SeqNum{4}, .trade_id = TradeId{1}, .maker_id = OrderId{11},
              .taker_id = OrderId{1}, .price = Price{18745}, .qty = Qty{50},
              .aggressor = Side::Buy, .last = false},
        OrderRemoved{.seq = SeqNum{5}, .id = OrderId{11}, .side = Side::Sell,
                     .price = Price{18745}, .open_qty = Qty{50}, .reason = RemoveReason::Filled,
                     .last = false},
        OrderEnded{.seq = SeqNum{6}, .id = OrderId{1}, .unfilled_qty = Qty{0},
                   .reason = EndReason::Filled, .last = true}
    ));
    EXPECT_EQ(book.best_ask(), Price{18746});
    EXPECT_EQ(book.depth_at(Side::Sell, Price{18746}), Qty{50});
    expect_sound_book();
}

// Mirror: bids id 10 at 18741 (first), id 11 at 18742 (better). A sell of 50 @18741 trades with
// id 11 at 18742. Checked with a focused matcher: some trade has maker 11 AND price 18742.
TEST_F(SubmitBook, SellTradesWithTheHighestBidFirst) {
    rest(OrderId{10}, Side::Buy, Price{18741}, Qty{50}, Timestamp{1ns});
    rest(OrderId{11}, Side::Buy, Price{18742}, Qty{50}, Timestamp{2ns});

    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Sell,
                                 .price = Price{18741}, .total_qty = Qty{50},
                                 .arrival_time = Timestamp{3ns}}),
              SubmitResult::Filled);

    EXPECT_THAT(recorder.events, Contains(VariantWith<Trade>(AllOf(
        Field("maker_id", &Trade::maker_id, OrderId{11}),
        Field("price", &Trade::price, Price{18742})
    ))));
    EXPECT_EQ(book.best_bid(), Price{18741});
    EXPECT_EQ(book.depth_at(Side::Buy, Price{18741}), Qty{50});
    expect_sound_book();
}

// ---------- Refused before any change ----------
// A refused submit sends only OrderRejected: no OrderAccepted, no trade, and the book is as before.

TEST_F(SubmitBook, ZeroQuantityIsRejectedAndChangesNothing) {
    rest(OrderId{10}, Side::Sell, Price{18745}, Qty{75}, Timestamp{1ns});

    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{18745}, .total_qty = Qty{0},
                                 .arrival_time = Timestamp{2ns}}),
              SubmitResult::ZeroQuantity);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderRejected{.seq = SeqNum{2}, .operation = Operation::Submit, .id = OrderId{1},
                      .reason = SubmitResult::ZeroQuantity, .last = true}
    ));
    EXPECT_EQ(book.depth_at(Side::Sell, Price{18745}), Qty{75});
    expect_sound_book();
}

// Id 1 is already resting as a bid. A new buy that reuses id 1 and would cross the ask is refused
// before it trades: checking first and changing second (exchange-core's simple version trades and
// only then rejects the remainder; a submit here never half-happens).
TEST_F(SubmitBook, DuplicateIdIsRejectedBeforeAnyTrade) {
    rest(OrderId{1}, Side::Buy, Price{18740}, Qty{100}, Timestamp{1ns});
    rest(OrderId{10}, Side::Sell, Price{18745}, Qty{75}, Timestamp{2ns});

    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{18745}, .total_qty = Qty{75},
                                 .arrival_time = Timestamp{3ns}}),
              SubmitResult::DuplicateOrderId);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderRejected{.seq = SeqNum{3}, .operation = Operation::Submit, .id = OrderId{1},
                      .reason = SubmitResult::DuplicateOrderId, .last = true}
    ));
    EXPECT_EQ(book.depth_at(Side::Sell, Price{18745}), Qty{75});
    EXPECT_EQ(book.find_order(OrderId{1})->price, Price{18740});
    expect_sound_book();
}

// Id 0 (no_order_id) and Side::None are sentinels that mean "no order" and "no side"
// inside a Trade. If a real order could carry them, a trade's "unknown taker" would be confused
// with that order. So submit refuses both, like any other bad request: only OrderRejected, no
// change.
TEST_F(SubmitBook, NoOrderIdIsRejectedAndChangesNothing) {
    rest(OrderId{10}, Side::Sell, Price{18745}, Qty{75}, Timestamp{1ns});

    EXPECT_EQ(book.submit_order({.id = no_order_id, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{18745}, .total_qty = Qty{75},
                                 .arrival_time = Timestamp{2ns}}),
              SubmitResult::InvalidOrderId);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderRejected{.seq = SeqNum{2}, .operation = Operation::Submit, .id = no_order_id,
                      .reason = SubmitResult::InvalidOrderId, .last = true}
    ));
    EXPECT_EQ(book.depth_at(Side::Sell, Price{18745}), Qty{75});
    expect_sound_book();
}

TEST_F(SubmitBook, SideNoneIsRejectedAndChangesNothing) {
    rest(OrderId{10}, Side::Sell, Price{18745}, Qty{75}, Timestamp{1ns});

    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::None,
                                 .price = Price{18745}, .total_qty = Qty{75},
                                 .arrival_time = Timestamp{2ns}}),
              SubmitResult::InvalidSide);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderRejected{.seq = SeqNum{2}, .operation = Operation::Submit, .id = OrderId{1},
                      .reason = SubmitResult::InvalidSide, .last = true}
    ));
    EXPECT_EQ(book.depth_at(Side::Sell, Price{18745}), Qty{75});
    EXPECT_FALSE(book.find_order(OrderId{1}).has_value());
    expect_sound_book();
}

// ---------- Trade ids ----------
// The book numbers its trades 1, 2, 3, ... for its whole life, not per call: a trade id names one
// trade forever, so a later correction can point at it. Two asks; two separate buys each take one.

TEST_F(SubmitBook, TradeIdsCountOnAcrossCalls) {
    rest(OrderId{10}, Side::Sell, Price{18745}, Qty{50}, Timestamp{1ns});
    rest(OrderId{11}, Side::Sell, Price{18746}, Qty{50}, Timestamp{2ns});

    ASSERT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{18745}, .total_qty = Qty{50},
                                 .arrival_time = Timestamp{3ns}}),
              SubmitResult::Filled);
    ASSERT_EQ(book.submit_order({.id = OrderId{2}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{18746}, .total_qty = Qty{50},
                                 .arrival_time = Timestamp{4ns}}),
              SubmitResult::Filled);

    // Events: seq 3-6 for the first buy (Accepted, Trade, Removed, Ended), 7-10 for the second.
    ASSERT_EQ(recorder.events.size(), 8u);
    EXPECT_EQ(std::get<Trade>(recorder.events[1]).trade_id, TradeId{1});
    EXPECT_EQ(std::get<Trade>(recorder.events[5]).trade_id, TradeId{2});
    expect_sound_book();
}

// ---------- is_crossed() ----------
// apply_add is the book-builder entry: it never matches, so it can build a crossed book on purpose.
// That is how these tests prove the check can say "crossed" (a check never seen to fire proves
// nothing, docs/conventions.md "Safety nets must be proven").

TEST(CrossedCheck, EmptyBookIsNotCrossed) {
    const OrderBook book;
    EXPECT_FALSE(book.is_crossed());
}

TEST(CrossedCheck, OneSidedBookIsNotCrossed) {
    OrderBook book;
    ASSERT_EQ(book.apply_add(OrderId{1}, Side::Buy, Price{18745}, Qty{100}, Timestamp{1ns}),
              ApplyAddResult::Accepted);
    EXPECT_FALSE(book.is_crossed());
}

TEST(CrossedCheck, BidBelowAskIsNotCrossed) {
    OrderBook book;
    ASSERT_EQ(book.apply_add(OrderId{1}, Side::Buy, Price{18744}, Qty{100}, Timestamp{1ns}),
              ApplyAddResult::Accepted);
    ASSERT_EQ(book.apply_add(OrderId{2}, Side::Sell, Price{18745}, Qty{75}, Timestamp{2ns}),
              ApplyAddResult::Accepted);
    EXPECT_FALSE(book.is_crossed());
}

// Bid equal to ask ("locked") counts: those two orders should have traded.
TEST(CrossedCheck, LockedBookCountsAsCrossed) {
    OrderBook book;
    ASSERT_EQ(book.apply_add(OrderId{1}, Side::Buy, Price{18745}, Qty{100}, Timestamp{1ns}),
              ApplyAddResult::Accepted);
    ASSERT_EQ(book.apply_add(OrderId{2}, Side::Sell, Price{18745}, Qty{75}, Timestamp{2ns}),
              ApplyAddResult::Accepted);
    EXPECT_TRUE(book.is_crossed());
}

TEST(CrossedCheck, BidAboveAskIsCrossed) {
    OrderBook book;
    ASSERT_EQ(book.apply_add(OrderId{1}, Side::Buy, Price{18746}, Qty{100}, Timestamp{1ns}),
              ApplyAddResult::Accepted);
    ASSERT_EQ(book.apply_add(OrderId{2}, Side::Sell, Price{18745}, Qty{75}, Timestamp{2ns}),
              ApplyAddResult::Accepted);
    EXPECT_TRUE(book.is_crossed());
}

// Crossed is a market-state rule, not a broken structure: check_invariants() still passes on a
// crossed book, and cancelling the crossing bid un-crosses it.
TEST(CrossedCheck, CrossedBookPassesTheStructuralCheckAndApplyCancelUncrossesIt) {
    OrderBook book;
    ASSERT_EQ(book.apply_add(OrderId{1}, Side::Buy, Price{18746}, Qty{100}, Timestamp{1ns}),
              ApplyAddResult::Accepted);
    ASSERT_EQ(book.apply_add(OrderId{2}, Side::Sell, Price{18745}, Qty{75}, Timestamp{2ns}),
              ApplyAddResult::Accepted);
    ASSERT_TRUE(book.is_crossed());
    EXPECT_EQ(book.check_invariants(), std::nullopt);

    ASSERT_EQ(book.apply_cancel(OrderId{1}), ApplyCancelResult::Cancelled);
    EXPECT_FALSE(book.is_crossed());
}
