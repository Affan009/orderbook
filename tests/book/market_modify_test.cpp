// modify_order with order type Market: a resting limit order becomes a market order. It leaves its
// queue, trades right now with no limit, and never rests again.
//
// Every expected event list below is worked by hand from these rules:
// - a market modify carries no price; one that does is refused (MarketWithPrice), and so is a limit
//   modify without one (MissingPrice). A refused modify sends only OrderRejected (operation
//   Modify) and changes nothing.
// - it opens with OrderModified: no price, order type Market, the quantity open after the modify
//   (the new total minus what has already traded), and the request's time.
// - it always loses its place: an empty price never equals the resting price, so it can never be
//   "unchanged" or "kept priority", even with a smaller quantity.
// - a new total at or below what has already traded cancels the order without trading
//   (OrderModified with 0 open, then OrderRemoved, reason Modified), as for a limit modify.
// - otherwise: OrderRemoved (reason Modified, the old price and open quantity), then the sweep
//   exactly as in submit (each Trade at the maker's price, then the maker's change), then
//   OrderEnded: Filled if nothing is left (result Filled), NoLiquidity if the other side ran out
//   (result Cancelled).
// - only the final event has last = true; sequence numbers and trade ids run on with no gap.

#include <chrono>
#include <optional>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "orderbook/book/order_book.hpp"
#include "test_utils.hpp"

using namespace std::chrono_literals;
using namespace orderbook::core;
using orderbook::book::ApplyExecuteResult;
using orderbook::book::EndReason;
using orderbook::book::ModifyResult;
using orderbook::book::Operation;
using orderbook::book::OrderEnded;
using orderbook::book::OrderModified;
using orderbook::book::OrderReduced;
using orderbook::book::OrderRejected;
using orderbook::book::OrderRemoved;
using orderbook::book::OrderType;
using orderbook::book::ReduceReason;
using orderbook::book::RemoveReason;
using orderbook::book::Trade;

using ::testing::ElementsAre;
using test_utils::test_owner;

class MarketModifyBook : public test_utils::MatchingBook {
protected:
    // The book most tests start from: asks 60 @ 18745, 30 @ 18750, 50 @ 18760 (sequence numbers
    // 1 to 3), and the bid that will be modified, 1: 100 @ 18740 (sequence number 4).
    void rest_three_asks_and_a_bid() {
        rest(OrderId{10}, Side::Sell, Price{18745}, Qty{60}, Timestamp{1ns});
        rest(OrderId{11}, Side::Sell, Price{18750}, Qty{30}, Timestamp{2ns});
        rest(OrderId{12}, Side::Sell, Price{18760}, Qty{50}, Timestamp{3ns});
        rest(OrderId{1}, Side::Buy, Price{18740}, Qty{100}, Timestamp{4ns});
    }
};

// ---------- Sweeps ----------

// Bid 1 becomes a market buy of 70: it takes the 60 at 18745 and 10 of the 30 at 18750, which keep
// their place with 20 left. Nothing is left of 1, so it ends Filled and is gone from the book.
TEST_F(MarketModifyBook, ABidTurnedMarketSweepsTheAsks) {
    rest_three_asks_and_a_bid();

    EXPECT_EQ(book.modify_order({.id = OrderId{1}, .owner = test_owner,
                                 .order_type = OrderType::Market, .price = std::nullopt,
                                 .total_qty = Qty{70}, .arrival_time = Timestamp{9ns}}),
              ModifyResult::Filled);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderModified{.seq = SeqNum{5}, .id = OrderId{1}, .price = std::nullopt,
                      .open_qty = Qty{70}, .arrival_time = Timestamp{9ns}, .side = Side::Buy,
                      .order_type = OrderType::Market, .last = false},
        OrderRemoved{.seq = SeqNum{6}, .id = OrderId{1}, .side = Side::Buy,
                     .price = Price{18740}, .open_qty = Qty{100},
                     .reason = RemoveReason::Modified, .last = false},
        Trade{.seq = SeqNum{7}, .trade_id = TradeId{1}, .maker_id = OrderId{10},
              .taker_id = OrderId{1}, .price = Price{18745}, .qty = Qty{60},
              .aggressor = Side::Buy, .last = false},
        OrderRemoved{.seq = SeqNum{8}, .id = OrderId{10}, .side = Side::Sell,
                     .price = Price{18745}, .open_qty = Qty{60}, .reason = RemoveReason::Filled,
                     .last = false},
        Trade{.seq = SeqNum{9}, .trade_id = TradeId{2}, .maker_id = OrderId{11},
              .taker_id = OrderId{1}, .price = Price{18750}, .qty = Qty{10},
              .aggressor = Side::Buy, .last = false},
        OrderReduced{.seq = SeqNum{10}, .id = OrderId{11}, .side = Side::Sell,
                     .price = Price{18750}, .open_qty = Qty{20}, .by = Qty{10},
                     .reason = ReduceReason::Filled, .last = false},
        OrderEnded{.seq = SeqNum{11}, .id = OrderId{1}, .unfilled_qty = Qty{0},
                   .reason = EndReason::Filled, .last = true}
    ));
    EXPECT_EQ(book.find_order(OrderId{1}), std::nullopt);
    EXPECT_EQ(book.best_bid(), std::nullopt);
    EXPECT_EQ(book.best_ask(), Price{18750});
    EXPECT_EQ(book.depth_at(Side::Sell, Price{18750}), Qty{20});
    expect_sound_book();
}

// Mirror, running out: ask 1 (100 @ 18760) becomes a market sell of 100. The bids hold 40 + 30 =
// 70; the other 30 are cancelled, the result is Cancelled, and both sides end empty.
TEST_F(MarketModifyBook, AnAskTurnedMarketTakesTheWholeSideAndTheRestIsCancelled) {
    rest(OrderId{10}, Side::Buy, Price{18742}, Qty{40}, Timestamp{1ns});
    rest(OrderId{11}, Side::Buy, Price{18740}, Qty{30}, Timestamp{2ns});
    rest(OrderId{1}, Side::Sell, Price{18760}, Qty{100}, Timestamp{3ns});

    EXPECT_EQ(book.modify_order({.id = OrderId{1}, .owner = test_owner,
                                 .order_type = OrderType::Market, .price = std::nullopt,
                                 .total_qty = Qty{100}, .arrival_time = Timestamp{9ns}}),
              ModifyResult::Cancelled);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderModified{.seq = SeqNum{4}, .id = OrderId{1}, .price = std::nullopt,
                      .open_qty = Qty{100}, .arrival_time = Timestamp{9ns}, .side = Side::Sell,
                      .order_type = OrderType::Market, .last = false},
        OrderRemoved{.seq = SeqNum{5}, .id = OrderId{1}, .side = Side::Sell,
                     .price = Price{18760}, .open_qty = Qty{100},
                     .reason = RemoveReason::Modified, .last = false},
        Trade{.seq = SeqNum{6}, .trade_id = TradeId{1}, .maker_id = OrderId{10},
              .taker_id = OrderId{1}, .price = Price{18742}, .qty = Qty{40},
              .aggressor = Side::Sell, .last = false},
        OrderRemoved{.seq = SeqNum{7}, .id = OrderId{10}, .side = Side::Buy,
                     .price = Price{18742}, .open_qty = Qty{40}, .reason = RemoveReason::Filled,
                     .last = false},
        Trade{.seq = SeqNum{8}, .trade_id = TradeId{2}, .maker_id = OrderId{11},
              .taker_id = OrderId{1}, .price = Price{18740}, .qty = Qty{30},
              .aggressor = Side::Sell, .last = false},
        OrderRemoved{.seq = SeqNum{9}, .id = OrderId{11}, .side = Side::Buy,
                     .price = Price{18740}, .open_qty = Qty{30}, .reason = RemoveReason::Filled,
                     .last = false},
        OrderEnded{.seq = SeqNum{10}, .id = OrderId{1}, .unfilled_qty = Qty{30},
                   .reason = EndReason::NoLiquidity, .last = true}
    ));
    EXPECT_EQ(book.find_order(OrderId{1}), std::nullopt);
    EXPECT_EQ(book.best_bid(), std::nullopt);
    EXPECT_EQ(book.best_ask(), std::nullopt);
    expect_sound_book();
}

// ---------- Never keeps its place ----------

// Bids 1 (100 @ 18742, first) and 2 (50 @ 18742); no asks. As a limit modify, 1 going down to 60 at
// the same price would keep its place. As a market modify it has no price to compare, so it leaves
// its queue, finds nothing to trade, and its 60 are cancelled. Bid 2 is now alone at the front.
TEST_F(MarketModifyBook, ASmallerMarketModifyStillLeavesItsQueue) {
    rest(OrderId{1}, Side::Buy, Price{18742}, Qty{100}, Timestamp{1ns});
    rest(OrderId{2}, Side::Buy, Price{18742}, Qty{50}, Timestamp{2ns});

    EXPECT_EQ(book.modify_order({.id = OrderId{1}, .owner = test_owner,
                                 .order_type = OrderType::Market, .price = std::nullopt,
                                 .total_qty = Qty{60}, .arrival_time = Timestamp{9ns}}),
              ModifyResult::Cancelled);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderModified{.seq = SeqNum{3}, .id = OrderId{1}, .price = std::nullopt,
                      .open_qty = Qty{60}, .arrival_time = Timestamp{9ns}, .side = Side::Buy,
                      .order_type = OrderType::Market, .last = false},
        OrderRemoved{.seq = SeqNum{4}, .id = OrderId{1}, .side = Side::Buy,
                     .price = Price{18742}, .open_qty = Qty{100},
                     .reason = RemoveReason::Modified, .last = false},
        OrderEnded{.seq = SeqNum{5}, .id = OrderId{1}, .unfilled_qty = Qty{60},
                   .reason = EndReason::NoLiquidity, .last = true}
    ));
    EXPECT_EQ(book.find_order(OrderId{1}), std::nullopt);
    EXPECT_EQ(book.queue_ahead(OrderId{2}), Qty{0});
    EXPECT_EQ(book.depth_at(Side::Buy, Price{18742}), Qty{50});
    expect_sound_book();
}

// ---------- What already traded counts ----------

// Bid 1 (100 @ 18740) had 30 executed by the feed, so 70 are open. A market modify to a total of
// 100 leaves 100 - 30 = 70 to trade: the 60 at 18745 and 10 of the 30 at 18750.
TEST_F(MarketModifyBook, OnlyWhatIsStillOpenSweeps) {
    rest(OrderId{10}, Side::Sell, Price{18745}, Qty{60}, Timestamp{1ns});
    rest(OrderId{11}, Side::Sell, Price{18750}, Qty{30}, Timestamp{2ns});
    rest(OrderId{1}, Side::Buy, Price{18740}, Qty{100}, Timestamp{3ns});
    ASSERT_EQ(book.apply_execute(OrderId{1}, Qty{30}, TradeId{501}, std::nullopt, false),
              ApplyExecuteResult::PartiallyFilled);   // sequence number 4; no trade is sent
    recorder.events.clear();

    EXPECT_EQ(book.modify_order({.id = OrderId{1}, .owner = test_owner,
                                 .order_type = OrderType::Market, .price = std::nullopt,
                                 .total_qty = Qty{100}, .arrival_time = Timestamp{9ns}}),
              ModifyResult::Filled);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderModified{.seq = SeqNum{5}, .id = OrderId{1}, .price = std::nullopt,
                      .open_qty = Qty{70}, .arrival_time = Timestamp{9ns}, .side = Side::Buy,
                      .order_type = OrderType::Market, .last = false},
        OrderRemoved{.seq = SeqNum{6}, .id = OrderId{1}, .side = Side::Buy,
                     .price = Price{18740}, .open_qty = Qty{70},
                     .reason = RemoveReason::Modified, .last = false},
        Trade{.seq = SeqNum{7}, .trade_id = TradeId{1}, .maker_id = OrderId{10},
              .taker_id = OrderId{1}, .price = Price{18745}, .qty = Qty{60},
              .aggressor = Side::Buy, .last = false},
        OrderRemoved{.seq = SeqNum{8}, .id = OrderId{10}, .side = Side::Sell,
                     .price = Price{18745}, .open_qty = Qty{60}, .reason = RemoveReason::Filled,
                     .last = false},
        Trade{.seq = SeqNum{9}, .trade_id = TradeId{2}, .maker_id = OrderId{11},
              .taker_id = OrderId{1}, .price = Price{18750}, .qty = Qty{10},
              .aggressor = Side::Buy, .last = false},
        OrderReduced{.seq = SeqNum{10}, .id = OrderId{11}, .side = Side::Sell,
                     .price = Price{18750}, .open_qty = Qty{20}, .by = Qty{10},
                     .reason = ReduceReason::Filled, .last = false},
        OrderEnded{.seq = SeqNum{11}, .id = OrderId{1}, .unfilled_qty = Qty{0},
                   .reason = EndReason::Filled, .last = true}
    ));
    EXPECT_EQ(book.depth_at(Side::Sell, Price{18750}), Qty{20});
    expect_sound_book();
}

// Same start, but the new total is 30: all the trader wants has already traded. The order is
// cancelled and trades nothing, even though asks are there to sweep.
TEST_F(MarketModifyBook, ATotalAlreadyTradedCancelsWithoutTrading) {
    rest(OrderId{10}, Side::Sell, Price{18745}, Qty{60}, Timestamp{1ns});
    rest(OrderId{11}, Side::Sell, Price{18750}, Qty{30}, Timestamp{2ns});
    rest(OrderId{1}, Side::Buy, Price{18740}, Qty{100}, Timestamp{3ns});
    ASSERT_EQ(book.apply_execute(OrderId{1}, Qty{30}, TradeId{501}, std::nullopt, false),
              ApplyExecuteResult::PartiallyFilled);   // sequence number 4; no trade is sent
    recorder.events.clear();

    EXPECT_EQ(book.modify_order({.id = OrderId{1}, .owner = test_owner,
                                 .order_type = OrderType::Market, .price = std::nullopt,
                                 .total_qty = Qty{30}, .arrival_time = Timestamp{9ns}}),
              ModifyResult::Cancelled);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderModified{.seq = SeqNum{5}, .id = OrderId{1}, .price = std::nullopt,
                      .open_qty = Qty{0}, .arrival_time = Timestamp{9ns}, .side = Side::Buy,
                      .order_type = OrderType::Market, .last = false},
        OrderRemoved{.seq = SeqNum{6}, .id = OrderId{1}, .side = Side::Buy,
                     .price = Price{18740}, .open_qty = Qty{70},
                     .reason = RemoveReason::Modified, .last = true}
    ));
    EXPECT_EQ(book.find_order(OrderId{1}), std::nullopt);
    EXPECT_EQ(book.depth_at(Side::Sell, Price{18745}), Qty{60});
    EXPECT_EQ(book.depth_at(Side::Sell, Price{18750}), Qty{30});
    expect_sound_book();
}

// ---------- Refused ----------

// A market modify that carries a price is refused; the bid stays exactly as it was.
TEST_F(MarketModifyBook, AMarketModifyWithAPriceIsRefused) {
    rest_three_asks_and_a_bid();

    EXPECT_EQ(book.modify_order({.id = OrderId{1}, .owner = test_owner,
                                 .order_type = OrderType::Market, .price = Price{18745},
                                 .total_qty = Qty{100}, .arrival_time = Timestamp{9ns}}),
              ModifyResult::MarketWithPrice);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderRejected{.seq = SeqNum{5}, .operation = Operation::Modify, .id = OrderId{1},
                      .reason = ModifyResult::MarketWithPrice, .last = true}
    ));
    EXPECT_EQ(book.find_order(OrderId{1})->price, Price{18740});
    EXPECT_EQ(book.depth_at(Side::Buy, Price{18740}), Qty{100});
    EXPECT_EQ(book.depth_at(Side::Sell, Price{18745}), Qty{60});
    expect_sound_book();
}

// A limit modify without a price is refused, not taken as a market modify: a forgotten price must
// never sweep the book.
TEST_F(MarketModifyBook, ALimitModifyWithoutAPriceIsRefused) {
    rest_three_asks_and_a_bid();

    EXPECT_EQ(book.modify_order({.id = OrderId{1}, .owner = test_owner, .price = std::nullopt,
                                 .total_qty = Qty{100}, .arrival_time = Timestamp{9ns}}),
              ModifyResult::MissingPrice);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderRejected{.seq = SeqNum{5}, .operation = Operation::Modify, .id = OrderId{1},
                      .reason = ModifyResult::MissingPrice, .last = true}
    ));
    EXPECT_EQ(book.find_order(OrderId{1})->price, Price{18740});
    EXPECT_EQ(book.depth_at(Side::Sell, Price{18745}), Qty{60});
    expect_sound_book();
}

// An unknown id is refused as unknown, before its type and price are looked at.
TEST_F(MarketModifyBook, AnUnknownIdIsCheckedBeforeTheTypeAndPrice) {
    rest_three_asks_and_a_bid();

    EXPECT_EQ(book.modify_order({.id = OrderId{99}, .owner = test_owner,
                                 .order_type = OrderType::Market, .price = Price{18745},
                                 .total_qty = Qty{100}, .arrival_time = Timestamp{9ns}}),
              ModifyResult::UnknownOrderId);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderRejected{.seq = SeqNum{5}, .operation = Operation::Modify, .id = OrderId{99},
                      .reason = ModifyResult::UnknownOrderId, .last = true}
    ));
    expect_sound_book();
}
