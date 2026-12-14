// submit_order with order type Market: no price; trade right now, best price first, with no limit,
// and never rest.
//
// Every expected event list below is worked by hand from these rules:
// - a market order sweeps the other side level by level until it is filled or the side is empty;
// - whatever is left is cancelled, whatever its time in force: GTC and IOC both end with
//   OrderEnded, reason NoLiquidity, and the result is Cancelled;
// - a market FOK trades only if the whole other side holds enough, at any price;
// - OrderAccepted reports the request as it was sent: no price, its order type, its time in force;
// - a market order that carries a price, and a limit order without one, are refused before any
//   change: only OrderRejected is sent.

#include <chrono>
#include <optional>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "orderbook/book/order_book.hpp"
#include "test_utils.hpp"

using namespace std::chrono_literals;
using namespace orderbook::core;
using orderbook::book::EndReason;
using orderbook::book::Operation;
using orderbook::book::OrderAccepted;
using orderbook::book::OrderAdded;
using orderbook::book::OrderEnded;
using orderbook::book::OrderReduced;
using orderbook::book::OrderRejected;
using orderbook::book::OrderRemoved;
using orderbook::book::OrderType;
using orderbook::book::ReduceReason;
using orderbook::book::RemoveReason;
using orderbook::book::SubmitResult;
using orderbook::book::TimeInForce;
using orderbook::book::Trade;

using ::testing::ElementsAre;
using test_utils::test_owner;

class MarketBook : public test_utils::MatchingBook {
protected:
    // The asks most tests start from: 60 @ 18745, 30 @ 18750, 50 @ 18760 (sequence numbers 1 to 3).
    void rest_three_asks() {
        rest(OrderId{10}, Side::Sell, Price{18745}, Qty{60}, Timestamp{1ns});
        rest(OrderId{11}, Side::Sell, Price{18750}, Qty{30}, Timestamp{2ns});
        rest(OrderId{12}, Side::Sell, Price{18760}, Qty{50}, Timestamp{3ns});
    }
};

// ---------- Sweeps ----------

// No limit: the buy goes through 18745 and 18750 and takes 10 of the 50 at 18760, which keep their
// place with 40 left. Nothing is left of the taker, so it ends Filled.
TEST_F(MarketBook, BuySweepsAsFarAsItNeeds) {
    rest_three_asks();

    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                 .order_type = OrderType::Market, .price = std::nullopt,
                                 .total_qty = Qty{100}, .arrival_time = Timestamp{4ns}}),
              SubmitResult::Filled);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderAccepted{.seq = SeqNum{4}, .id = OrderId{1}, .price = std::nullopt,
                      .total_qty = Qty{100}, .arrival_time = Timestamp{4ns}, .side = Side::Buy,
                      .order_type = OrderType::Market, .time_in_force = TimeInForce::GFD,
                      .last = false},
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
        Trade{.seq = SeqNum{9}, .trade_id = TradeId{3}, .maker_id = OrderId{12},
              .taker_id = OrderId{1}, .price = Price{18760}, .qty = Qty{10},
              .aggressor = Side::Buy, .last = false},
        OrderReduced{.seq = SeqNum{10}, .id = OrderId{12}, .side = Side::Sell,
                     .price = Price{18760}, .open_qty = Qty{40}, .by = Qty{10},
                     .reason = ReduceReason::Filled, .last = false},
        OrderEnded{.seq = SeqNum{11}, .id = OrderId{1}, .unfilled_qty = Qty{0},
                   .reason = EndReason::Filled, .last = true}
    ));
    EXPECT_EQ(book.best_ask(), Price{18760});
    EXPECT_EQ(book.depth_at(Side::Sell, Price{18760}), Qty{40});
    expect_sound_book();
}

// Mirror, running out: the bids hold 40 + 30 = 70 of the 100 offered. The other 30 are cancelled
// and the sell never rests.
TEST_F(MarketBook, SellTakesTheWholeSideAndTheRestIsCancelled) {
    rest(OrderId{10}, Side::Buy, Price{18742}, Qty{40}, Timestamp{1ns});
    rest(OrderId{11}, Side::Buy, Price{18740}, Qty{30}, Timestamp{2ns});

    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Sell,
                                 .order_type = OrderType::Market, .price = std::nullopt,
                                 .total_qty = Qty{100}, .arrival_time = Timestamp{3ns},
                                 .time_in_force = TimeInForce::IOC}),
              SubmitResult::Cancelled);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderAccepted{.seq = SeqNum{3}, .id = OrderId{1}, .price = std::nullopt,
                      .total_qty = Qty{100}, .arrival_time = Timestamp{3ns}, .side = Side::Sell,
                      .order_type = OrderType::Market, .time_in_force = TimeInForce::IOC,
                      .last = false},
        Trade{.seq = SeqNum{4}, .trade_id = TradeId{1}, .maker_id = OrderId{10},
              .taker_id = OrderId{1}, .price = Price{18742}, .qty = Qty{40},
              .aggressor = Side::Sell, .last = false},
        OrderRemoved{.seq = SeqNum{5}, .id = OrderId{10}, .side = Side::Buy,
                     .price = Price{18742}, .open_qty = Qty{40}, .reason = RemoveReason::Filled,
                     .last = false},
        Trade{.seq = SeqNum{6}, .trade_id = TradeId{2}, .maker_id = OrderId{11},
              .taker_id = OrderId{1}, .price = Price{18740}, .qty = Qty{30},
              .aggressor = Side::Sell, .last = false},
        OrderRemoved{.seq = SeqNum{7}, .id = OrderId{11}, .side = Side::Buy,
                     .price = Price{18740}, .open_qty = Qty{30}, .reason = RemoveReason::Filled,
                     .last = false},
        OrderEnded{.seq = SeqNum{8}, .id = OrderId{1}, .unfilled_qty = Qty{30},
                   .reason = EndReason::NoLiquidity, .last = true}
    ));
    EXPECT_FALSE(book.best_bid().has_value());
    EXPECT_FALSE(book.best_ask().has_value());
    expect_sound_book();
}

// GTC on a market order means the same as IOC: the 40 left are cancelled, not rested. The accepted
// event still reports GTC, because it reports the request as it was sent.
TEST_F(MarketBook, AGtcMarketOrderNeverRests) {
    rest(OrderId{10}, Side::Sell, Price{18745}, Qty{60}, Timestamp{1ns});

    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                 .order_type = OrderType::Market, .price = std::nullopt,
                                 .total_qty = Qty{100}, .arrival_time = Timestamp{2ns},
                                 .time_in_force = TimeInForce::GTC}),
              SubmitResult::Cancelled);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderAccepted{.seq = SeqNum{2}, .id = OrderId{1}, .price = std::nullopt,
                      .total_qty = Qty{100}, .arrival_time = Timestamp{2ns}, .side = Side::Buy,
                      .order_type = OrderType::Market, .time_in_force = TimeInForce::GTC,
                      .last = false},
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
    EXPECT_EQ(book.find_order(OrderId{1}), std::nullopt);
    expect_sound_book();
}

// The other side is empty: nothing trades, the order is accepted and ends at once.
TEST_F(MarketBook, IntoAnEmptyBookEndsWithNothingTraded) {
    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                 .order_type = OrderType::Market, .price = std::nullopt,
                                 .total_qty = Qty{100}, .arrival_time = Timestamp{1ns}}),
              SubmitResult::Cancelled);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderAccepted{.seq = SeqNum{1}, .id = OrderId{1}, .price = std::nullopt,
                      .total_qty = Qty{100}, .arrival_time = Timestamp{1ns}, .side = Side::Buy,
                      .order_type = OrderType::Market, .time_in_force = TimeInForce::GFD,
                      .last = false},
        OrderEnded{.seq = SeqNum{2}, .id = OrderId{1}, .unfilled_qty = Qty{100},
                   .reason = EndReason::NoLiquidity, .last = true}
    ));
    EXPECT_FALSE(book.best_bid().has_value());
    expect_sound_book();
}

// ---------- Market FOK ----------

// With no limit every level counts, however far away: 60 @ 18745 and 40 of the 500 @ 19500.
TEST_F(MarketBook, AFokFillsAtAnyPriceWhenTheSideHoldsEnough) {
    rest(OrderId{10}, Side::Sell, Price{18745}, Qty{60}, Timestamp{1ns});
    rest(OrderId{11}, Side::Sell, Price{19500}, Qty{500}, Timestamp{2ns});

    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                 .order_type = OrderType::Market, .price = std::nullopt,
                                 .total_qty = Qty{100}, .arrival_time = Timestamp{3ns},
                                 .time_in_force = TimeInForce::FOK}),
              SubmitResult::Filled);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderAccepted{.seq = SeqNum{3}, .id = OrderId{1}, .price = std::nullopt,
                      .total_qty = Qty{100}, .arrival_time = Timestamp{3ns}, .side = Side::Buy,
                      .order_type = OrderType::Market, .time_in_force = TimeInForce::FOK,
                      .last = false},
        Trade{.seq = SeqNum{4}, .trade_id = TradeId{1}, .maker_id = OrderId{10},
              .taker_id = OrderId{1}, .price = Price{18745}, .qty = Qty{60},
              .aggressor = Side::Buy, .last = false},
        OrderRemoved{.seq = SeqNum{5}, .id = OrderId{10}, .side = Side::Sell,
                     .price = Price{18745}, .open_qty = Qty{60}, .reason = RemoveReason::Filled,
                     .last = false},
        Trade{.seq = SeqNum{6}, .trade_id = TradeId{2}, .maker_id = OrderId{11},
              .taker_id = OrderId{1}, .price = Price{19500}, .qty = Qty{40},
              .aggressor = Side::Buy, .last = false},
        OrderReduced{.seq = SeqNum{7}, .id = OrderId{11}, .side = Side::Sell,
                     .price = Price{19500}, .open_qty = Qty{460}, .by = Qty{40},
                     .reason = ReduceReason::Filled, .last = false},
        OrderEnded{.seq = SeqNum{8}, .id = OrderId{1}, .unfilled_qty = Qty{0},
                   .reason = EndReason::Filled, .last = true}
    ));
    expect_sound_book();
}

// The whole side holds 60 + 30 + 50 = 140 and 150 are wanted: nothing trades, nothing changes.
TEST_F(MarketBook, AFokIsKilledWhenTheWholeSideHoldsTooLittle) {
    rest_three_asks();

    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                 .order_type = OrderType::Market, .price = std::nullopt,
                                 .total_qty = Qty{150}, .arrival_time = Timestamp{4ns},
                                 .time_in_force = TimeInForce::FOK}),
              SubmitResult::Cancelled);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderAccepted{.seq = SeqNum{4}, .id = OrderId{1}, .price = std::nullopt,
                      .total_qty = Qty{150}, .arrival_time = Timestamp{4ns}, .side = Side::Buy,
                      .order_type = OrderType::Market, .time_in_force = TimeInForce::FOK,
                      .last = false},
        OrderEnded{.seq = SeqNum{5}, .id = OrderId{1}, .unfilled_qty = Qty{150},
                   .reason = EndReason::InsufficientQty, .last = true}
    ));
    EXPECT_EQ(book.depth_at(Side::Sell, Price{18745}), Qty{60});
    EXPECT_EQ(book.depth_at(Side::Sell, Price{18750}), Qty{30});
    EXPECT_EQ(book.depth_at(Side::Sell, Price{18760}), Qty{50});
    expect_sound_book();
}

// ---------- Refused ----------

// A market order that carries a price is refused, as at Cboe: the price would be ignored, so the
// trader has made a mistake. The ask that would have traded is untouched.
TEST_F(MarketBook, AMarketOrderWithAPriceIsRefused) {
    rest(OrderId{10}, Side::Sell, Price{18745}, Qty{60}, Timestamp{1ns});

    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                 .order_type = OrderType::Market, .price = Price{18745},
                                 .total_qty = Qty{60}, .arrival_time = Timestamp{2ns}}),
              SubmitResult::MarketWithPrice);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderRejected{.seq = SeqNum{2}, .operation = Operation::Submit, .id = OrderId{1},
                      .reason = SubmitResult::MarketWithPrice, .last = true}
    ));
    EXPECT_EQ(book.depth_at(Side::Sell, Price{18745}), Qty{60});
    expect_sound_book();
}

// A limit order without a price is refused, not taken as a market order: a forgotten price must
// never sweep the book.
TEST_F(MarketBook, ALimitOrderWithoutAPriceIsRefused) {
    rest(OrderId{10}, Side::Sell, Price{18745}, Qty{60}, Timestamp{1ns});

    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                 .price = std::nullopt, .total_qty = Qty{60},
                                 .arrival_time = Timestamp{2ns}}),
              SubmitResult::MissingPrice);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderRejected{.seq = SeqNum{2}, .operation = Operation::Submit, .id = OrderId{1},
                      .reason = SubmitResult::MissingPrice, .last = true}
    ));
    EXPECT_EQ(book.depth_at(Side::Sell, Price{18745}), Qty{60});
    EXPECT_FALSE(book.best_bid().has_value());
    expect_sound_book();
}

// ---------- Around it ----------

// A request that does not set an order type is a limit order, and its accepted event says so
// (it sets no time in force either, so that is GFD).
TEST_F(MarketBook, ARequestWithoutAnOrderTypeIsALimitOrder) {
    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{18740}, .total_qty = Qty{50},
                                 .arrival_time = Timestamp{1ns}}),
              SubmitResult::Rested);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderAccepted{.seq = SeqNum{1}, .id = OrderId{1}, .price = Price{18740},
                      .total_qty = Qty{50}, .arrival_time = Timestamp{1ns}, .side = Side::Buy,
                      .order_type = OrderType::Limit, .time_in_force = TimeInForce::GFD,
                      .last = false},
        OrderAdded{.seq = SeqNum{2}, .id = OrderId{1}, .side = Side::Buy, .price = Price{18740},
                   .open_qty = Qty{50}, .last = true}
    ));
    expect_sound_book();
}
