// The protection limit: a book setting, in ticks, that stops a market order at a fixed distance
// from the best opposite price. Every test here uses a book with a band of 10 ticks; a book without
// one (the default) sweeps with no limit, as market_test.cpp checks.
//
// Every expected event list below is worked by hand from these rules:
// - the limit is worked out once, when the market order arrives: best ask + 10 for a buy, best
//   bid - 10 for a sell. It does not move as levels empty during the sweep.
// - a price exactly at the limit may trade; a price beyond it may not.
// - what is left is cancelled (OrderEnded, result Cancelled). The reason is ProtectionLimit when
//   orders remain beyond the limit, and NoLiquidity when the other side ran out.
// - a market FOK checks only what lies within the limit; too little there ends it with
//   InsufficientQty and nothing trades.
// - a modify to a market order is protected the same way, with the limit worked out when the
//   modify arrives.
// - a limit order is not affected: its own price is its limit.
// - the band is a PriceDelta (a distance in ticks, not a price level). A band of 0 trades only at
//   the best price; a negative band is a setup mistake: the constructor throws
//   std::invalid_argument.
// - the limit saturates: if best ask + band (or best bid - band) would go past the largest (or
//   smallest) Price, the limit is that Price, never an overflow.

#include <chrono>
#include <cstdint>
#include <limits>
#include <optional>
#include <stdexcept>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "orderbook/book/order_book.hpp"
#include "test_utils.hpp"

using namespace std::chrono_literals;
using namespace orderbook::core;
using orderbook::book::ApplyAddResult;
using orderbook::book::BookConfig;
using orderbook::book::EndReason;
using orderbook::book::ModifyResult;
using orderbook::book::OrderAccepted;
using orderbook::book::OrderBook;
using orderbook::book::OrderEnded;
using orderbook::book::OrderModified;
using orderbook::book::OrderReduced;
using orderbook::book::OrderRemoved;
using orderbook::book::OrderType;
using orderbook::book::ReduceReason;
using orderbook::book::RemoveReason;
using orderbook::book::SubmitResult;
using orderbook::book::TimeInForce;
using orderbook::book::Trade;

using ::testing::ElementsAre;
using test_utils::test_owner;

// The widest band a PriceDelta can hold: adding it to any price would overflow without saturation.
constexpr PriceDelta largest_band{std::numeric_limits<std::int64_t>::max()};

// Like test_utils::MatchingBook, but the book is built with a protection band of 10 ticks.
class ProtectedBook : public ::testing::Test {
protected:
    // Puts a resting order on a book through the book-builder entry, owned by test_owner so a
    // trader's modify can act on it, then forgets its event. The tests with another band build
    // their own book on the same recorder.
    void rest_on(OrderBook& target, OrderId id, Side side, Price price, Qty open_qty,
                 Timestamp time) {
        ASSERT_EQ(target.apply_add(id, side, price, open_qty, time), ApplyAddResult::Accepted);
        test_utils::set_owner(target, id, test_owner);
        recorder.events.clear();
    }
    void rest(OrderId id, Side side, Price price, Qty open_qty, Timestamp time) {
        rest_on(book, id, side, price, open_qty, time);
    }

    // The asks most tests start from: 60 @ 18745, 30 @ 18750, 50 @ 18760 (sequence numbers 1 to 3).
    // With the band of 10, a market buy may go up to 18755: the 50 at 18760 are beyond it.
    void rest_three_asks() {
        rest(OrderId{10}, Side::Sell, Price{18745}, Qty{60}, Timestamp{1ns});
        rest(OrderId{11}, Side::Sell, Price{18750}, Qty{30}, Timestamp{2ns});
        rest(OrderId{12}, Side::Sell, Price{18760}, Qty{50}, Timestamp{3ns});
    }

    void expect_sound_book() const {
        EXPECT_FALSE(book.is_crossed());
        EXPECT_EQ(book.check_invariants(), std::nullopt);
    }

    test_utils::RecordingListener recorder;
    OrderBook book{recorder, {.protection_band = PriceDelta{10}}};
};

// ---------- Stopped at the limit ----------

// The limit is 18745 + 10 = 18755. The buy takes 60 and 30; the 50 at 18760 are beyond the limit,
// so the other 10 are cancelled. Had the limit moved once 18745 and 18750 emptied (18760 + 10), the
// 50 at 18760 would have traded: this test also shows the limit is fixed on arrival.
TEST_F(ProtectedBook, ABuyStopsAtTheLimitAndTheRestIsCancelled) {
    rest_three_asks();

    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                 .order_type = OrderType::Market, .price = std::nullopt,
                                 .total_qty = Qty{100}, .arrival_time = Timestamp{4ns}}),
              SubmitResult::Cancelled);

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
        OrderEnded{.seq = SeqNum{9}, .id = OrderId{1}, .unfilled_qty = Qty{10},
                   .reason = EndReason::ProtectionLimit, .last = true}
    ));
    EXPECT_EQ(book.best_ask(), Price{18760});
    EXPECT_EQ(book.depth_at(Side::Sell, Price{18760}), Qty{50});
    expect_sound_book();
}

// Mirror: bids 40 @ 18742, 30 @ 18735, 50 @ 18731. The limit is 18742 - 10 = 18732. The sell takes
// 40 and 30; the 50 at 18731 are below the limit, so the other 30 are cancelled.
TEST_F(ProtectedBook, ASellStopsAtTheLimitAndTheRestIsCancelled) {
    rest(OrderId{10}, Side::Buy, Price{18742}, Qty{40}, Timestamp{1ns});
    rest(OrderId{11}, Side::Buy, Price{18735}, Qty{30}, Timestamp{2ns});
    rest(OrderId{12}, Side::Buy, Price{18731}, Qty{50}, Timestamp{3ns});

    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Sell,
                                 .order_type = OrderType::Market, .price = std::nullopt,
                                 .total_qty = Qty{100}, .arrival_time = Timestamp{4ns}}),
              SubmitResult::Cancelled);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderAccepted{.seq = SeqNum{4}, .id = OrderId{1}, .price = std::nullopt,
                      .total_qty = Qty{100}, .arrival_time = Timestamp{4ns}, .side = Side::Sell,
                      .order_type = OrderType::Market, .time_in_force = TimeInForce::GFD,
                      .last = false},
        Trade{.seq = SeqNum{5}, .trade_id = TradeId{1}, .maker_id = OrderId{10},
              .taker_id = OrderId{1}, .price = Price{18742}, .qty = Qty{40},
              .aggressor = Side::Sell, .last = false},
        OrderRemoved{.seq = SeqNum{6}, .id = OrderId{10}, .side = Side::Buy,
                     .price = Price{18742}, .open_qty = Qty{40}, .reason = RemoveReason::Filled,
                     .last = false},
        Trade{.seq = SeqNum{7}, .trade_id = TradeId{2}, .maker_id = OrderId{11},
              .taker_id = OrderId{1}, .price = Price{18735}, .qty = Qty{30},
              .aggressor = Side::Sell, .last = false},
        OrderRemoved{.seq = SeqNum{8}, .id = OrderId{11}, .side = Side::Buy,
                     .price = Price{18735}, .open_qty = Qty{30}, .reason = RemoveReason::Filled,
                     .last = false},
        OrderEnded{.seq = SeqNum{9}, .id = OrderId{1}, .unfilled_qty = Qty{30},
                   .reason = EndReason::ProtectionLimit, .last = true}
    ));
    EXPECT_EQ(book.best_bid(), Price{18731});
    EXPECT_EQ(book.depth_at(Side::Buy, Price{18731}), Qty{50});
    expect_sound_book();
}

// ---------- At and within the limit ----------

// Asks 60 @ 18745 and 50 @ 18755: the second level sits exactly on the limit (18745 + 10), so it
// may trade. The buy takes 60, then 40 of the 50, and is filled.
TEST_F(ProtectedBook, APriceExactlyAtTheLimitTrades) {
    rest(OrderId{10}, Side::Sell, Price{18745}, Qty{60}, Timestamp{1ns});
    rest(OrderId{11}, Side::Sell, Price{18755}, Qty{50}, Timestamp{2ns});

    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                 .order_type = OrderType::Market, .price = std::nullopt,
                                 .total_qty = Qty{100}, .arrival_time = Timestamp{3ns}}),
              SubmitResult::Filled);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderAccepted{.seq = SeqNum{3}, .id = OrderId{1}, .price = std::nullopt,
                      .total_qty = Qty{100}, .arrival_time = Timestamp{3ns}, .side = Side::Buy,
                      .order_type = OrderType::Market, .time_in_force = TimeInForce::GFD,
                      .last = false},
        Trade{.seq = SeqNum{4}, .trade_id = TradeId{1}, .maker_id = OrderId{10},
              .taker_id = OrderId{1}, .price = Price{18745}, .qty = Qty{60},
              .aggressor = Side::Buy, .last = false},
        OrderRemoved{.seq = SeqNum{5}, .id = OrderId{10}, .side = Side::Sell,
                     .price = Price{18745}, .open_qty = Qty{60}, .reason = RemoveReason::Filled,
                     .last = false},
        Trade{.seq = SeqNum{6}, .trade_id = TradeId{2}, .maker_id = OrderId{11},
              .taker_id = OrderId{1}, .price = Price{18755}, .qty = Qty{40},
              .aggressor = Side::Buy, .last = false},
        OrderReduced{.seq = SeqNum{7}, .id = OrderId{11}, .side = Side::Sell,
                     .price = Price{18755}, .open_qty = Qty{10}, .by = Qty{40},
                     .reason = ReduceReason::Filled, .last = false},
        OrderEnded{.seq = SeqNum{8}, .id = OrderId{1}, .unfilled_qty = Qty{0},
                   .reason = EndReason::Filled, .last = true}
    ));
    EXPECT_EQ(book.depth_at(Side::Sell, Price{18755}), Qty{10});
    expect_sound_book();
}

// Asks 60 @ 18745 and 30 @ 18750 only, both within the limit. The buy takes all 90 and the side is
// empty: nothing lies beyond the limit, so the reason is NoLiquidity, not ProtectionLimit.
TEST_F(ProtectedBook, RunningOutWithinTheLimitIsNoLiquidity) {
    rest(OrderId{10}, Side::Sell, Price{18745}, Qty{60}, Timestamp{1ns});
    rest(OrderId{11}, Side::Sell, Price{18750}, Qty{30}, Timestamp{2ns});

    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                 .order_type = OrderType::Market, .price = std::nullopt,
                                 .total_qty = Qty{100}, .arrival_time = Timestamp{3ns}}),
              SubmitResult::Cancelled);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderAccepted{.seq = SeqNum{3}, .id = OrderId{1}, .price = std::nullopt,
                      .total_qty = Qty{100}, .arrival_time = Timestamp{3ns}, .side = Side::Buy,
                      .order_type = OrderType::Market, .time_in_force = TimeInForce::GFD,
                      .last = false},
        Trade{.seq = SeqNum{4}, .trade_id = TradeId{1}, .maker_id = OrderId{10},
              .taker_id = OrderId{1}, .price = Price{18745}, .qty = Qty{60},
              .aggressor = Side::Buy, .last = false},
        OrderRemoved{.seq = SeqNum{5}, .id = OrderId{10}, .side = Side::Sell,
                     .price = Price{18745}, .open_qty = Qty{60}, .reason = RemoveReason::Filled,
                     .last = false},
        Trade{.seq = SeqNum{6}, .trade_id = TradeId{2}, .maker_id = OrderId{11},
              .taker_id = OrderId{1}, .price = Price{18750}, .qty = Qty{30},
              .aggressor = Side::Buy, .last = false},
        OrderRemoved{.seq = SeqNum{7}, .id = OrderId{11}, .side = Side::Sell,
                     .price = Price{18750}, .open_qty = Qty{30}, .reason = RemoveReason::Filled,
                     .last = false},
        OrderEnded{.seq = SeqNum{8}, .id = OrderId{1}, .unfilled_qty = Qty{10},
                   .reason = EndReason::NoLiquidity, .last = true}
    ));
    EXPECT_EQ(book.best_ask(), std::nullopt);
    expect_sound_book();
}

// An empty other side has no best price to measure from. Nothing can trade either way, so the order
// ends with NoLiquidity and all of it unfilled.
TEST_F(ProtectedBook, AnEmptyOtherSideIsNoLiquidity) {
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
    EXPECT_EQ(book.find_order(OrderId{1}), std::nullopt);
    expect_sound_book();
}

// ---------- FOK ----------

// Within the limit (up to 18755) the asks hold 60 + 30 = 90: a market FOK of 90 fills.
TEST_F(ProtectedBook, AMarketFokFillsWhenTheLimitHoldsEnough) {
    rest_three_asks();

    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                 .order_type = OrderType::Market, .price = std::nullopt,
                                 .total_qty = Qty{90}, .arrival_time = Timestamp{4ns},
                                 .time_in_force = TimeInForce::FOK}),
              SubmitResult::Filled);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderAccepted{.seq = SeqNum{4}, .id = OrderId{1}, .price = std::nullopt,
                      .total_qty = Qty{90}, .arrival_time = Timestamp{4ns}, .side = Side::Buy,
                      .order_type = OrderType::Market, .time_in_force = TimeInForce::FOK,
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
        OrderEnded{.seq = SeqNum{9}, .id = OrderId{1}, .unfilled_qty = Qty{0},
                   .reason = EndReason::Filled, .last = true}
    ));
    expect_sound_book();
}

// A market FOK of 100: the whole side holds 140, but only 90 lie within the limit. It is killed
// and nothing trades.
TEST_F(ProtectedBook, AMarketFokIsKilledWhenOnlyTheWholeSideHoldsEnough) {
    rest_three_asks();

    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                 .order_type = OrderType::Market, .price = std::nullopt,
                                 .total_qty = Qty{100}, .arrival_time = Timestamp{4ns},
                                 .time_in_force = TimeInForce::FOK}),
              SubmitResult::Cancelled);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderAccepted{.seq = SeqNum{4}, .id = OrderId{1}, .price = std::nullopt,
                      .total_qty = Qty{100}, .arrival_time = Timestamp{4ns}, .side = Side::Buy,
                      .order_type = OrderType::Market, .time_in_force = TimeInForce::FOK,
                      .last = false},
        OrderEnded{.seq = SeqNum{5}, .id = OrderId{1}, .unfilled_qty = Qty{100},
                   .reason = EndReason::InsufficientQty, .last = true}
    ));
    EXPECT_EQ(book.depth_at(Side::Sell, Price{18745}), Qty{60});
    EXPECT_EQ(book.depth_at(Side::Sell, Price{18750}), Qty{30});
    EXPECT_EQ(book.depth_at(Side::Sell, Price{18760}), Qty{50});
    expect_sound_book();
}

// ---------- Modify to a market order ----------

// Bid 1 (100 @ 18740) becomes a market buy of 100. The limit is worked out when the modify arrives:
// 18745 + 10 = 18755. It takes 60 and 30; the other 10 are cancelled at the limit.
TEST_F(ProtectedBook, AModifyToAMarketOrderStopsAtTheLimit) {
    rest_three_asks();
    rest(OrderId{1}, Side::Buy, Price{18740}, Qty{100}, Timestamp{4ns});

    EXPECT_EQ(book.modify_order({.id = OrderId{1}, .owner = test_owner,
                                 .order_type = OrderType::Market, .price = std::nullopt,
                                 .total_qty = Qty{100}, .arrival_time = Timestamp{9ns}}),
              ModifyResult::Cancelled);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderModified{.seq = SeqNum{5}, .id = OrderId{1}, .price = std::nullopt,
                      .open_qty = Qty{100}, .arrival_time = Timestamp{9ns}, .side = Side::Buy,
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
              .taker_id = OrderId{1}, .price = Price{18750}, .qty = Qty{30},
              .aggressor = Side::Buy, .last = false},
        OrderRemoved{.seq = SeqNum{10}, .id = OrderId{11}, .side = Side::Sell,
                     .price = Price{18750}, .open_qty = Qty{30}, .reason = RemoveReason::Filled,
                     .last = false},
        OrderEnded{.seq = SeqNum{11}, .id = OrderId{1}, .unfilled_qty = Qty{10},
                   .reason = EndReason::ProtectionLimit, .last = true}
    ));
    EXPECT_EQ(book.find_order(OrderId{1}), std::nullopt);
    EXPECT_EQ(book.depth_at(Side::Sell, Price{18760}), Qty{50});
    expect_sound_book();
}

// ---------- Not affected ----------

// A limit buy of 100 @ 18760 goes beyond 18755: the band is for market orders only, and a limit
// order's own price is its limit. It takes 60, 30 and 10 of the 50 at 18760.
TEST_F(ProtectedBook, ALimitOrderIsNotStoppedByTheBand) {
    rest_three_asks();

    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{18760}, .total_qty = Qty{100},
                                 .arrival_time = Timestamp{4ns}}),
              SubmitResult::Filled);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderAccepted{.seq = SeqNum{4}, .id = OrderId{1}, .price = Price{18760},
                      .total_qty = Qty{100}, .arrival_time = Timestamp{4ns}, .side = Side::Buy,
                      .order_type = OrderType::Limit, .time_in_force = TimeInForce::GFD,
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
    expect_sound_book();
}

// ---------- Other bands ----------

// A band of 0: only the best price may trade. Asks 60 @ 18745 and 30 @ 18750; the buy takes the 60
// and the other 40 are cancelled at the limit.
TEST_F(ProtectedBook, ABandOfZeroTradesOnlyAtTheBestPrice) {
    OrderBook best_only{recorder, {.protection_band = PriceDelta{0}}};
    rest_on(best_only, OrderId{10}, Side::Sell, Price{18745}, Qty{60}, Timestamp{1ns});
    rest_on(best_only, OrderId{11}, Side::Sell, Price{18750}, Qty{30}, Timestamp{2ns});

    EXPECT_EQ(best_only.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                      .order_type = OrderType::Market, .price = std::nullopt,
                                      .total_qty = Qty{100}, .arrival_time = Timestamp{3ns}}),
              SubmitResult::Cancelled);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderAccepted{.seq = SeqNum{3}, .id = OrderId{1}, .price = std::nullopt,
                      .total_qty = Qty{100}, .arrival_time = Timestamp{3ns}, .side = Side::Buy,
                      .order_type = OrderType::Market, .time_in_force = TimeInForce::GFD,
                      .last = false},
        Trade{.seq = SeqNum{4}, .trade_id = TradeId{1}, .maker_id = OrderId{10},
              .taker_id = OrderId{1}, .price = Price{18745}, .qty = Qty{60},
              .aggressor = Side::Buy, .last = false},
        OrderRemoved{.seq = SeqNum{5}, .id = OrderId{10}, .side = Side::Sell,
                     .price = Price{18745}, .open_qty = Qty{60}, .reason = RemoveReason::Filled,
                     .last = false},
        OrderEnded{.seq = SeqNum{6}, .id = OrderId{1}, .unfilled_qty = Qty{40},
                   .reason = EndReason::ProtectionLimit, .last = true}
    ));
    EXPECT_EQ(best_only.depth_at(Side::Sell, Price{18750}), Qty{30});
    EXPECT_FALSE(best_only.is_crossed());
    EXPECT_EQ(best_only.check_invariants(), std::nullopt);
}

// The largest band: 18745 + band would overflow, so the limit saturates at the largest Price and
// the buy sweeps like an unprotected one: 60, 30, then 10 of the 50. The asan preset stops on any
// signed overflow, so this also proves the sum is never computed past the limit.
TEST_F(ProtectedBook, AHugeBandSaturatesInsteadOfOverflowingForABuy) {
    OrderBook wide{recorder, {.protection_band = largest_band}};
    rest_on(wide, OrderId{10}, Side::Sell, Price{18745}, Qty{60}, Timestamp{1ns});
    rest_on(wide, OrderId{11}, Side::Sell, Price{18750}, Qty{30}, Timestamp{2ns});
    rest_on(wide, OrderId{12}, Side::Sell, Price{18760}, Qty{50}, Timestamp{3ns});

    EXPECT_EQ(wide.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                 .order_type = OrderType::Market, .price = std::nullopt,
                                 .total_qty = Qty{100}, .arrival_time = Timestamp{4ns}}),
              SubmitResult::Filled);

    EXPECT_EQ(wide.best_ask(), Price{18760});
    EXPECT_EQ(wide.depth_at(Side::Sell, Price{18760}), Qty{40});
    EXPECT_FALSE(wide.is_crossed());
    EXPECT_EQ(wide.check_invariants(), std::nullopt);
}

// Mirror, with negative prices (some futures trade below zero): -100 - band would go below the
// smallest Price, so the limit saturates there. The sell takes 40 @ -100 and 10 of the 30 @ -200.
TEST_F(ProtectedBook, AHugeBandSaturatesInsteadOfOverflowingForASell) {
    OrderBook wide{recorder, {.protection_band = largest_band}};
    rest_on(wide, OrderId{10}, Side::Buy, Price{-100}, Qty{40}, Timestamp{1ns});
    rest_on(wide, OrderId{11}, Side::Buy, Price{-200}, Qty{30}, Timestamp{2ns});

    EXPECT_EQ(wide.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Sell,
                                 .order_type = OrderType::Market, .price = std::nullopt,
                                 .total_qty = Qty{50}, .arrival_time = Timestamp{3ns}}),
              SubmitResult::Filled);

    EXPECT_EQ(wide.best_bid(), Price{-200});
    EXPECT_EQ(wide.depth_at(Side::Buy, Price{-200}), Qty{20});
    EXPECT_FALSE(wide.is_crossed());
    EXPECT_EQ(wide.check_invariants(), std::nullopt);
}

// ---------- Setup ----------

// The band comes from configuration: a negative band is a mistake, reported in release builds too.
// 0 is a real setting (best price only), and no band at all is the default.
TEST(ProtectionSetup, ANegativeBandIsRefused) {
    test_utils::RecordingListener recorder;

    EXPECT_THROW(OrderBook(recorder, BookConfig{.protection_band = PriceDelta{-1}}),
                 std::invalid_argument);
    EXPECT_THROW(OrderBook(recorder, BookConfig{.protection_band = PriceDelta{-5}}),
                 std::invalid_argument);
    EXPECT_NO_THROW(OrderBook(recorder, BookConfig{.protection_band = PriceDelta{0}}));
    EXPECT_NO_THROW(OrderBook(recorder, BookConfig{.protection_band = PriceDelta{10}}));
    EXPECT_NO_THROW(OrderBook(recorder, BookConfig{}));
    EXPECT_NO_THROW(OrderBook{recorder});
}
