// Pro-rata matching: a book built with MatchRule::ProRata shares each taker among all the orders at
// the best price level by size, instead of oldest first (decision 0031).
//
// Every expected result below is worked by hand from these rules:
// - per level, the shares come from share_pro_rata (pro_rata_test.cpp): share = floor(open x
//   incoming / level total); a share under the book's minimum becomes 0; what is left goes oldest
//   first, with no minimum; incoming >= level total fills every order whole;
// - one Trade per order whose share is above 0, in queue order (oldest first), at the level's
//   price, each followed by that order's OrderReduced (Filled) or OrderRemoved (Filled); an order
//   whose share is 0 gets no event;
// - the taker then moves to the next level exactly as under time priority (limit, IOC, FOK and
//   the final OrderAdded / OrderEnded do not change);
// - sequence numbers run on from the setup orders with no gap; only the final event has
//   last = true.
// The standard level, oldest first: A (id 1) 10, B (id 2) 25, C (id 3) 5, total 40, all at 10000.
// The resting orders belong to other_owner unless a test says otherwise, and no self-match mode
// is set outside the self-match section.
//
// Self-match under pro-rata (decision 0031), checked once per level, before sharing:
// - any of the taker firm's own orders at the level counts, even one whose share would be 0;
// - CancelNewest: nobody at the level trades; the taker's remaining quantity is cancelled;
// - CancelOldest: every own order at the level is removed, then the others share the taker;
// - CancelBoth: nobody at the level trades; the oldest own order and the taker are cancelled;
// - Decrement: own orders and the taker shrink, oldest first, until one is used up; a taker with
//   quantity left is shared among the others;
// - trades at earlier levels stand; a FOK is killed untouched if a level it needs holds an own
//   order (CancelOldest: own orders are simply not counted).
// The main cases have a mirror on the other side (bids are sorted the other way).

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
using orderbook::book::ModifyResult;
using orderbook::book::BookConfig;
using orderbook::book::EndReason;
using orderbook::book::MatchRule;
using orderbook::book::OrderAccepted;
using orderbook::book::OrderAdded;
using orderbook::book::OrderBook;
using orderbook::book::OrderEnded;
using orderbook::book::OrderModified;
using orderbook::book::OrderReduced;
using orderbook::book::OrderRemoved;
using orderbook::book::OrderRequest;
using orderbook::book::OrderType;
using orderbook::book::ReduceReason;
using orderbook::book::RemoveReason;
using orderbook::book::SelfMatchMode;
using orderbook::book::SubmitResult;
using orderbook::book::TimeInForce;
using orderbook::book::Trade;

// Named one by one rather than `using namespace ::testing` (see submit_test.cpp).
using ::testing::ElementsAre;
using test_utils::other_owner;
using test_utils::test_owner;

// ---------- Shared setup ----------
class ProRataBook : public ::testing::Test {
protected:
    // Rests an order on `venue` through the book-builder entry, owned by other_owner, then forgets
    // its event. Each setup order still uses one sequence number.
    void rest(OrderBook& venue, OrderId id, Side side, Price price, Qty open_qty, Timestamp time) {
        ASSERT_EQ(venue.apply_add(id, side, price, open_qty, time), ApplyAddResult::Accepted);
        test_utils::set_owner(venue, id, other_owner);
        recorder.events.clear();
    }

    // The standard level on `side` at 10000: A 10, B 25, C 5 (sequence numbers 1-3).
    void rest_level(OrderBook& venue, Side side) {
        rest(venue, OrderId{1}, side, Price{10000}, Qty{10}, Timestamp{1ns});
        rest(venue, OrderId{2}, side, Price{10000}, Qty{25}, Timestamp{2ns});
        rest(venue, OrderId{3}, side, Price{10000}, Qty{5}, Timestamp{3ns});
    }

    // Rests an order of the taker's own firm (test_owner).
    void rest_own(OrderBook& venue, OrderId id, Side side, Price price, Qty open_qty,
                  Timestamp time) {
        rest(venue, id, side, price, open_qty, time);
        test_utils::set_owner(venue, id, test_owner);
    }
    // Rests a feed order: no owner, so never a self-match.
    void rest_feed(OrderBook& venue, OrderId id, Side side, Price price, Qty open_qty,
                   Timestamp time) {
        ASSERT_EQ(venue.apply_add(id, side, price, open_qty, time), ApplyAddResult::Accepted);
        recorder.events.clear();
    }

    // The taker: test_owner's order #10, arriving at 9 ns.
    static OrderRequest taker(Side side, Price price, Qty qty,
                              TimeInForce time_in_force = TimeInForce::GFD,
                              std::optional<SelfMatchMode> mode = std::nullopt) {
        return {.id = OrderId{10}, .owner = test_owner, .side = side, .price = price,
                .total_qty = qty, .arrival_time = Timestamp{9ns}, .time_in_force = time_in_force,
                .self_match = mode};
    }
    static OrderAccepted accepted(SeqNum seq, Side side, Price price, Qty qty,
                                  TimeInForce time_in_force = TimeInForce::GFD) {
        return {.seq = seq, .id = OrderId{10}, .price = price, .total_qty = qty,
                .arrival_time = Timestamp{9ns}, .side = side, .time_in_force = time_in_force,
                .last = false};
    }
    static Trade trade(SeqNum seq, TradeId trade_id, OrderId maker, Price price, Qty qty,
                       Side aggressor) {
        return {.seq = seq, .trade_id = trade_id, .maker_id = maker, .taker_id = OrderId{10},
                .price = price, .qty = qty, .aggressor = aggressor, .last = false};
    }
    static OrderReduced reduced(SeqNum seq, OrderId id, Side side, Price price, Qty open, Qty by) {
        return {.seq = seq, .id = id, .side = side, .price = price, .open_qty = open, .by = by,
                .reason = ReduceReason::Filled, .last = false};
    }
    static OrderRemoved removed(SeqNum seq, OrderId id, Side side, Price price, Qty open) {
        return {.seq = seq, .id = id, .side = side, .price = price, .open_qty = open,
                .reason = RemoveReason::Filled, .last = false};
    }

    static OrderRemoved removed_self(SeqNum seq, OrderId id, Side side, Price price, Qty open) {
        return {.seq = seq, .id = id, .side = side, .price = price, .open_qty = open,
                .reason = RemoveReason::SelfMatch, .last = false};
    }
    static OrderReduced reduced_self(SeqNum seq, OrderId id, Side side, Price price, Qty open,
                                     Qty by) {
        return {.seq = seq, .id = id, .side = side, .price = price, .open_qty = open, .by = by,
                .reason = ReduceReason::SelfMatch, .last = false};
    }
    static OrderEnded ended(SeqNum seq, Qty unfilled, EndReason reason) {
        return {.seq = seq, .id = OrderId{10}, .unfilled_qty = unfilled, .reason = reason,
                .last = true};
    }

    // The self-match level, Eurex's picture (R0248 pp. 137-139): asks at 10000, A (id 1, another
    // firm) 100, B (id 2, another firm) 200, M (id 3, the taker's firm) 50 (sequence numbers 1-3).
    void rest_eurex_level(OrderBook& venue) {
        rest(venue, OrderId{1}, Side::Sell, Price{10000}, Qty{100}, Timestamp{1ns});
        rest(venue, OrderId{2}, Side::Sell, Price{10000}, Qty{200}, Timestamp{2ns});
        rest_own(venue, OrderId{3}, Side::Sell, Price{10000}, Qty{50}, Timestamp{3ns});
    }
    // Two own orders: asks at 10000, A (id 1, another firm) 100, M1 (id 2) 30, M2 (id 3) 20.
    void rest_two_own(OrderBook& venue) {
        rest(venue, OrderId{1}, Side::Sell, Price{10000}, Qty{100}, Timestamp{1ns});
        rest_own(venue, OrderId{2}, Side::Sell, Price{10000}, Qty{30}, Timestamp{2ns});
        rest_own(venue, OrderId{3}, Side::Sell, Price{10000}, Qty{20}, Timestamp{3ns});
    }

    static void expect_sound(const OrderBook& venue) {
        EXPECT_FALSE(venue.is_crossed());
        EXPECT_EQ(venue.check_invariants(), std::nullopt);
    }

    test_utils::RecordingListener recorder;
    OrderBook book{recorder, BookConfig{.match_rule = MatchRule::ProRata}};
};

// ---------- 1. The taker is smaller than the level: shares, leftover to the oldest ----------

// Buy 12 against A 10, B 25, C 5: floors 3, 7, 1 (sum 11); the 1 left goes to A, the oldest.
// Final 4, 7, 1: three trades in queue order, every order keeps the rest and its place.
TEST_F(ProRataBook, BuySmallerThanTheLevelIsSharedBySize) {
    rest_level(book, Side::Sell);

    EXPECT_EQ(book.submit_order(taker(Side::Buy, Price{10000}, Qty{12})), SubmitResult::Filled);

    EXPECT_THAT(recorder.events, ElementsAre(
        accepted(SeqNum{4}, Side::Buy, Price{10000}, Qty{12}),
        trade(SeqNum{5}, TradeId{1}, OrderId{1}, Price{10000}, Qty{4}, Side::Buy),
        reduced(SeqNum{6}, OrderId{1}, Side::Sell, Price{10000}, Qty{6}, Qty{4}),
        trade(SeqNum{7}, TradeId{2}, OrderId{2}, Price{10000}, Qty{7}, Side::Buy),
        reduced(SeqNum{8}, OrderId{2}, Side::Sell, Price{10000}, Qty{18}, Qty{7}),
        trade(SeqNum{9}, TradeId{3}, OrderId{3}, Price{10000}, Qty{1}, Side::Buy),
        reduced(SeqNum{10}, OrderId{3}, Side::Sell, Price{10000}, Qty{4}, Qty{1}),
        OrderEnded{.seq = SeqNum{11}, .id = OrderId{10}, .unfilled_qty = Qty{0},
                   .reason = EndReason::Filled, .last = true}
    ));
    EXPECT_EQ(book.depth_at(Side::Sell, Price{10000}), Qty{28});
    EXPECT_EQ(book.find_order(OrderId{1})->executed_qty, Qty{4});
    EXPECT_EQ(book.find_order(OrderId{2})->executed_qty, Qty{7});
    EXPECT_EQ(book.find_order(OrderId{3})->executed_qty, Qty{1});
    // Every order kept its place: A is still first.
    EXPECT_EQ(book.queue_ahead(OrderId{1}), Qty{0});
    EXPECT_EQ(book.queue_ahead(OrderId{3}), Qty{24});
    expect_sound(book);
}

// Mirror: sell 12 against bids A 10, B 25, C 5 at 10000.
TEST_F(ProRataBook, SellSmallerThanTheLevelIsSharedBySize) {
    rest_level(book, Side::Buy);

    EXPECT_EQ(book.submit_order(taker(Side::Sell, Price{10000}, Qty{12})), SubmitResult::Filled);

    EXPECT_THAT(recorder.events, ElementsAre(
        accepted(SeqNum{4}, Side::Sell, Price{10000}, Qty{12}),
        trade(SeqNum{5}, TradeId{1}, OrderId{1}, Price{10000}, Qty{4}, Side::Sell),
        reduced(SeqNum{6}, OrderId{1}, Side::Buy, Price{10000}, Qty{6}, Qty{4}),
        trade(SeqNum{7}, TradeId{2}, OrderId{2}, Price{10000}, Qty{7}, Side::Sell),
        reduced(SeqNum{8}, OrderId{2}, Side::Buy, Price{10000}, Qty{18}, Qty{7}),
        trade(SeqNum{9}, TradeId{3}, OrderId{3}, Price{10000}, Qty{1}, Side::Sell),
        reduced(SeqNum{10}, OrderId{3}, Side::Buy, Price{10000}, Qty{4}, Qty{1}),
        OrderEnded{.seq = SeqNum{11}, .id = OrderId{10}, .unfilled_qty = Qty{0},
                   .reason = EndReason::Filled, .last = true}
    ));
    EXPECT_EQ(book.depth_at(Side::Buy, Price{10000}), Qty{28});
    expect_sound(book);
}

// ---------- 2. The taker equals the level: every order fills whole, the level goes ----------

// Buy 40 = the level's total: A, B and C each trade whole and are removed. The last trade erases
// the level itself, so the loop must stop without touching it again (under ASan, comparing with
// the erased level's end() is a use-after-free).
TEST_F(ProRataBook, BuyEqualToTheLevelFillsEveryOrderAndEmptiesIt) {
    rest_level(book, Side::Sell);

    EXPECT_EQ(book.submit_order(taker(Side::Buy, Price{10000}, Qty{40})), SubmitResult::Filled);

    EXPECT_THAT(recorder.events, ElementsAre(
        accepted(SeqNum{4}, Side::Buy, Price{10000}, Qty{40}),
        trade(SeqNum{5}, TradeId{1}, OrderId{1}, Price{10000}, Qty{10}, Side::Buy),
        removed(SeqNum{6}, OrderId{1}, Side::Sell, Price{10000}, Qty{10}),
        trade(SeqNum{7}, TradeId{2}, OrderId{2}, Price{10000}, Qty{25}, Side::Buy),
        removed(SeqNum{8}, OrderId{2}, Side::Sell, Price{10000}, Qty{25}),
        trade(SeqNum{9}, TradeId{3}, OrderId{3}, Price{10000}, Qty{5}, Side::Buy),
        removed(SeqNum{10}, OrderId{3}, Side::Sell, Price{10000}, Qty{5}),
        OrderEnded{.seq = SeqNum{11}, .id = OrderId{10}, .unfilled_qty = Qty{0},
                   .reason = EndReason::Filled, .last = true}
    ));
    EXPECT_EQ(book.best_ask(), std::nullopt);
    EXPECT_EQ(book.best_bid(), std::nullopt);
    expect_sound(book);
}

// Mirror: sell 40 against bids A 10, B 25, C 5; the bid level goes.
TEST_F(ProRataBook, SellEqualToTheLevelFillsEveryOrderAndEmptiesIt) {
    rest_level(book, Side::Buy);

    EXPECT_EQ(book.submit_order(taker(Side::Sell, Price{10000}, Qty{40})), SubmitResult::Filled);

    EXPECT_THAT(recorder.events, ElementsAre(
        accepted(SeqNum{4}, Side::Sell, Price{10000}, Qty{40}),
        trade(SeqNum{5}, TradeId{1}, OrderId{1}, Price{10000}, Qty{10}, Side::Sell),
        removed(SeqNum{6}, OrderId{1}, Side::Buy, Price{10000}, Qty{10}),
        trade(SeqNum{7}, TradeId{2}, OrderId{2}, Price{10000}, Qty{25}, Side::Sell),
        removed(SeqNum{8}, OrderId{2}, Side::Buy, Price{10000}, Qty{25}),
        trade(SeqNum{9}, TradeId{3}, OrderId{3}, Price{10000}, Qty{5}, Side::Sell),
        removed(SeqNum{10}, OrderId{3}, Side::Buy, Price{10000}, Qty{5}),
        OrderEnded{.seq = SeqNum{11}, .id = OrderId{10}, .unfilled_qty = Qty{0},
                   .reason = EndReason::Filled, .last = true}
    ));
    EXPECT_EQ(book.best_bid(), std::nullopt);
    expect_sound(book);
}

// ---------- 3. The taker is larger than the level: on to the next level ----------

// Asks: the standard level at 10000, then D (id 4) 20 at 10001 (sequence numbers 1-4). Buy 50 up
// to 10001: the first level fills whole (40); 10 are left for the second, where D is the only
// order and takes all 10. The second level is shared afresh: nothing from the first level is
// left over in the shares.
TEST_F(ProRataBook, BuyLargerThanTheLevelMovesToTheNextLevel) {
    rest_level(book, Side::Sell);
    rest(book, OrderId{4}, Side::Sell, Price{10001}, Qty{20}, Timestamp{4ns});

    EXPECT_EQ(book.submit_order(taker(Side::Buy, Price{10001}, Qty{50})), SubmitResult::Filled);

    EXPECT_THAT(recorder.events, ElementsAre(
        accepted(SeqNum{5}, Side::Buy, Price{10001}, Qty{50}),
        trade(SeqNum{6}, TradeId{1}, OrderId{1}, Price{10000}, Qty{10}, Side::Buy),
        removed(SeqNum{7}, OrderId{1}, Side::Sell, Price{10000}, Qty{10}),
        trade(SeqNum{8}, TradeId{2}, OrderId{2}, Price{10000}, Qty{25}, Side::Buy),
        removed(SeqNum{9}, OrderId{2}, Side::Sell, Price{10000}, Qty{25}),
        trade(SeqNum{10}, TradeId{3}, OrderId{3}, Price{10000}, Qty{5}, Side::Buy),
        removed(SeqNum{11}, OrderId{3}, Side::Sell, Price{10000}, Qty{5}),
        trade(SeqNum{12}, TradeId{4}, OrderId{4}, Price{10001}, Qty{10}, Side::Buy),
        reduced(SeqNum{13}, OrderId{4}, Side::Sell, Price{10001}, Qty{10}, Qty{10}),
        OrderEnded{.seq = SeqNum{14}, .id = OrderId{10}, .unfilled_qty = Qty{0},
                   .reason = EndReason::Filled, .last = true}
    ));
    EXPECT_EQ(book.best_ask(), Price{10001});
    EXPECT_EQ(book.depth_at(Side::Sell, Price{10001}), Qty{10});
    expect_sound(book);
}

// Bids: the standard level at 10000, then two orders at 9999, D (id 4) 30 then E (id 5) 10
// (sequence numbers 1-5). Sell 48 down to 9999: the first level fills whole (40); 8 are left for
// 9999, shared between D and E alone: floors 6 and 2, nothing left. Shares from the first level
// (three entries) must not leak into the second (two entries).
TEST_F(ProRataBook, SellLargerThanTheLevelSharesTheNextLevelAfresh) {
    rest_level(book, Side::Buy);
    rest(book, OrderId{4}, Side::Buy, Price{9999}, Qty{30}, Timestamp{4ns});
    rest(book, OrderId{5}, Side::Buy, Price{9999}, Qty{10}, Timestamp{5ns});

    EXPECT_EQ(book.submit_order(taker(Side::Sell, Price{9999}, Qty{48})), SubmitResult::Filled);

    EXPECT_THAT(recorder.events, ElementsAre(
        accepted(SeqNum{6}, Side::Sell, Price{9999}, Qty{48}),
        trade(SeqNum{7}, TradeId{1}, OrderId{1}, Price{10000}, Qty{10}, Side::Sell),
        removed(SeqNum{8}, OrderId{1}, Side::Buy, Price{10000}, Qty{10}),
        trade(SeqNum{9}, TradeId{2}, OrderId{2}, Price{10000}, Qty{25}, Side::Sell),
        removed(SeqNum{10}, OrderId{2}, Side::Buy, Price{10000}, Qty{25}),
        trade(SeqNum{11}, TradeId{3}, OrderId{3}, Price{10000}, Qty{5}, Side::Sell),
        removed(SeqNum{12}, OrderId{3}, Side::Buy, Price{10000}, Qty{5}),
        trade(SeqNum{13}, TradeId{4}, OrderId{4}, Price{9999}, Qty{6}, Side::Sell),
        reduced(SeqNum{14}, OrderId{4}, Side::Buy, Price{9999}, Qty{24}, Qty{6}),
        trade(SeqNum{15}, TradeId{5}, OrderId{5}, Price{9999}, Qty{2}, Side::Sell),
        reduced(SeqNum{16}, OrderId{5}, Side::Buy, Price{9999}, Qty{8}, Qty{2}),
        OrderEnded{.seq = SeqNum{17}, .id = OrderId{10}, .unfilled_qty = Qty{0},
                   .reason = EndReason::Filled, .last = true}
    ));
    EXPECT_EQ(book.best_bid(), Price{9999});
    EXPECT_EQ(book.depth_at(Side::Buy, Price{9999}), Qty{32});
    expect_sound(book);
}

// The limit still stops the walk: buy 50 only up to 10000 takes the whole first level and rests
// its last 10 at 10000; D at 10001 is untouched.
TEST_F(ProRataBook, TheLimitStopsTheWalkAndTheRestRests) {
    rest_level(book, Side::Sell);
    rest(book, OrderId{4}, Side::Sell, Price{10001}, Qty{20}, Timestamp{4ns});

    EXPECT_EQ(book.submit_order(taker(Side::Buy, Price{10000}, Qty{50})),
              SubmitResult::PartiallyFilled);

    EXPECT_THAT(recorder.events, ElementsAre(
        accepted(SeqNum{5}, Side::Buy, Price{10000}, Qty{50}),
        trade(SeqNum{6}, TradeId{1}, OrderId{1}, Price{10000}, Qty{10}, Side::Buy),
        removed(SeqNum{7}, OrderId{1}, Side::Sell, Price{10000}, Qty{10}),
        trade(SeqNum{8}, TradeId{2}, OrderId{2}, Price{10000}, Qty{25}, Side::Buy),
        removed(SeqNum{9}, OrderId{2}, Side::Sell, Price{10000}, Qty{25}),
        trade(SeqNum{10}, TradeId{3}, OrderId{3}, Price{10000}, Qty{5}, Side::Buy),
        removed(SeqNum{11}, OrderId{3}, Side::Sell, Price{10000}, Qty{5}),
        OrderAdded{.seq = SeqNum{12}, .id = OrderId{10}, .side = Side::Buy, .price = Price{10000},
                   .open_qty = Qty{10}, .last = true}
    ));
    EXPECT_EQ(book.best_bid(), Price{10000});
    EXPECT_EQ(book.find_order(OrderId{10})->executed_qty, Qty{40});
    EXPECT_EQ(book.depth_at(Side::Sell, Price{10001}), Qty{20});
    expect_sound(book);
}

// ---------- 4. The minimum share comes from the book ----------

// Minimum 2. Buy 12: floors 3, 7, 1; C's 1 is under the minimum and becomes 0; the 2 left go to A,
// the oldest (the leftover has no minimum). Final 5, 7, 0: two trades, and nothing at all for C.
TEST_F(ProRataBook, AShareUnderTheBooksMinimumGetsNoTrade) {
    OrderBook venue{recorder, BookConfig{.match_rule = MatchRule::ProRata,
                                         .pro_rata_minimum = Qty{2}}};
    rest_level(venue, Side::Sell);

    EXPECT_EQ(venue.submit_order(taker(Side::Buy, Price{10000}, Qty{12})), SubmitResult::Filled);

    EXPECT_THAT(recorder.events, ElementsAre(
        accepted(SeqNum{4}, Side::Buy, Price{10000}, Qty{12}),
        trade(SeqNum{5}, TradeId{1}, OrderId{1}, Price{10000}, Qty{5}, Side::Buy),
        reduced(SeqNum{6}, OrderId{1}, Side::Sell, Price{10000}, Qty{5}, Qty{5}),
        trade(SeqNum{7}, TradeId{2}, OrderId{2}, Price{10000}, Qty{7}, Side::Buy),
        reduced(SeqNum{8}, OrderId{2}, Side::Sell, Price{10000}, Qty{18}, Qty{7}),
        OrderEnded{.seq = SeqNum{9}, .id = OrderId{10}, .unfilled_qty = Qty{0},
                   .reason = EndReason::Filled, .last = true}
    ));
    EXPECT_EQ(venue.find_order(OrderId{3})->open_qty, Qty{5});
    EXPECT_EQ(venue.find_order(OrderId{3})->executed_qty, Qty{0});
    expect_sound(venue);
}

// ---------- 5. Every share rounds down to 0: the leftover alone ----------

// Buy 1: floors 0, 0, 0; the 1 left goes to A. One trade; B and C get no event.
TEST_F(ProRataBook, ATakerTooSmallToShareGoesToTheOldest) {
    rest_level(book, Side::Sell);

    EXPECT_EQ(book.submit_order(taker(Side::Buy, Price{10000}, Qty{1})), SubmitResult::Filled);

    EXPECT_THAT(recorder.events, ElementsAre(
        accepted(SeqNum{4}, Side::Buy, Price{10000}, Qty{1}),
        trade(SeqNum{5}, TradeId{1}, OrderId{1}, Price{10000}, Qty{1}, Side::Buy),
        reduced(SeqNum{6}, OrderId{1}, Side::Sell, Price{10000}, Qty{9}, Qty{1}),
        OrderEnded{.seq = SeqNum{7}, .id = OrderId{10}, .unfilled_qty = Qty{0},
                   .reason = EndReason::Filled, .last = true}
    ));
    EXPECT_EQ(book.depth_at(Side::Sell, Price{10000}), Qty{39});
    expect_sound(book);
}

// ---------- Time in force: unchanged by the rule ----------

// A FOK checks the level's total before trading, as under time priority: 12 fit, so it fills with
// the same shares as case 1.
TEST_F(ProRataBook, AFokThatFitsIsSharedLikeAnyTaker) {
    rest_level(book, Side::Sell);

    EXPECT_EQ(book.submit_order(taker(Side::Buy, Price{10000}, Qty{12}, TimeInForce::FOK)),
              SubmitResult::Filled);

    EXPECT_THAT(recorder.events, ElementsAre(
        accepted(SeqNum{4}, Side::Buy, Price{10000}, Qty{12}, TimeInForce::FOK),
        trade(SeqNum{5}, TradeId{1}, OrderId{1}, Price{10000}, Qty{4}, Side::Buy),
        reduced(SeqNum{6}, OrderId{1}, Side::Sell, Price{10000}, Qty{6}, Qty{4}),
        trade(SeqNum{7}, TradeId{2}, OrderId{2}, Price{10000}, Qty{7}, Side::Buy),
        reduced(SeqNum{8}, OrderId{2}, Side::Sell, Price{10000}, Qty{18}, Qty{7}),
        trade(SeqNum{9}, TradeId{3}, OrderId{3}, Price{10000}, Qty{1}, Side::Buy),
        reduced(SeqNum{10}, OrderId{3}, Side::Sell, Price{10000}, Qty{4}, Qty{1}),
        OrderEnded{.seq = SeqNum{11}, .id = OrderId{10}, .unfilled_qty = Qty{0},
                   .reason = EndReason::Filled, .last = true}
    ));
    expect_sound(book);
}

// A FOK for 41 when 40 rest within its limit is killed untouched.
TEST_F(ProRataBook, AFokThatDoesNotFitIsKilled) {
    rest_level(book, Side::Sell);

    EXPECT_EQ(book.submit_order(taker(Side::Buy, Price{10000}, Qty{41}, TimeInForce::FOK)),
              SubmitResult::Cancelled);

    EXPECT_THAT(recorder.events, ElementsAre(
        accepted(SeqNum{4}, Side::Buy, Price{10000}, Qty{41}, TimeInForce::FOK),
        OrderEnded{.seq = SeqNum{5}, .id = OrderId{10}, .unfilled_qty = Qty{41},
                   .reason = EndReason::InsufficientQty, .last = true}
    ));
    EXPECT_EQ(book.depth_at(Side::Sell, Price{10000}), Qty{40});
    expect_sound(book);
}

// An IOC for 50 up to 10000 takes the whole level (40) and its other 10 are cancelled.
TEST_F(ProRataBook, AnIocTakesTheLevelAndTheRestIsCancelled) {
    rest_level(book, Side::Sell);

    EXPECT_EQ(book.submit_order(taker(Side::Buy, Price{10000}, Qty{50}, TimeInForce::IOC)),
              SubmitResult::Cancelled);

    EXPECT_THAT(recorder.events, ElementsAre(
        accepted(SeqNum{4}, Side::Buy, Price{10000}, Qty{50}, TimeInForce::IOC),
        trade(SeqNum{5}, TradeId{1}, OrderId{1}, Price{10000}, Qty{10}, Side::Buy),
        removed(SeqNum{6}, OrderId{1}, Side::Sell, Price{10000}, Qty{10}),
        trade(SeqNum{7}, TradeId{2}, OrderId{2}, Price{10000}, Qty{25}, Side::Buy),
        removed(SeqNum{8}, OrderId{2}, Side::Sell, Price{10000}, Qty{25}),
        trade(SeqNum{9}, TradeId{3}, OrderId{3}, Price{10000}, Qty{5}, Side::Buy),
        removed(SeqNum{10}, OrderId{3}, Side::Sell, Price{10000}, Qty{5}),
        OrderEnded{.seq = SeqNum{11}, .id = OrderId{10}, .unfilled_qty = Qty{10},
                   .reason = EndReason::NoLiquidity, .last = true}
    ));
    EXPECT_EQ(book.best_ask(), std::nullopt);
    expect_sound(book);
}

// ---------- Other paths into matching: unchanged by the rule ----------

// A market buy of 12 has no price limit, but it still meets one level at a time: the same shares
// as case 1, 4, 7, 1.
TEST_F(ProRataBook, AMarketOrderIsSharedLikeAnyTaker) {
    rest_level(book, Side::Sell);

    EXPECT_EQ(book.submit_order({.id = OrderId{10}, .owner = test_owner, .side = Side::Buy,
                                 .order_type = OrderType::Market, .price = std::nullopt,
                                 .total_qty = Qty{12}, .arrival_time = Timestamp{9ns}}),
              SubmitResult::Filled);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderAccepted{.seq = SeqNum{4}, .id = OrderId{10}, .price = std::nullopt,
                      .total_qty = Qty{12}, .arrival_time = Timestamp{9ns}, .side = Side::Buy,
                      .order_type = OrderType::Market, .last = false},
        trade(SeqNum{5}, TradeId{1}, OrderId{1}, Price{10000}, Qty{4}, Side::Buy),
        reduced(SeqNum{6}, OrderId{1}, Side::Sell, Price{10000}, Qty{6}, Qty{4}),
        trade(SeqNum{7}, TradeId{2}, OrderId{2}, Price{10000}, Qty{7}, Side::Buy),
        reduced(SeqNum{8}, OrderId{2}, Side::Sell, Price{10000}, Qty{18}, Qty{7}),
        trade(SeqNum{9}, TradeId{3}, OrderId{3}, Price{10000}, Qty{1}, Side::Buy),
        reduced(SeqNum{10}, OrderId{3}, Side::Sell, Price{10000}, Qty{4}, Qty{1}),
        OrderEnded{.seq = SeqNum{11}, .id = OrderId{10}, .unfilled_qty = Qty{0},
                   .reason = EndReason::Filled, .last = true}
    ));
    expect_sound(book);
}

// The taker's own bid #10, 12 at 9998 (sequence number 4), moves up to 10000 and crosses: it
// leaves its old place, then is shared over A, B and C like a new order, 4, 7, 1.
TEST_F(ProRataBook, ACrossingModifyIsSharedLikeANewOrder) {
    rest_level(book, Side::Sell);
    rest(book, OrderId{10}, Side::Buy, Price{9998}, Qty{12}, Timestamp{4ns});
    test_utils::set_owner(book, OrderId{10}, test_owner);

    EXPECT_EQ(book.modify_order({.id = OrderId{10}, .owner = test_owner, .price = Price{10000},
                                 .total_qty = Qty{12}, .arrival_time = Timestamp{9ns}}),
              ModifyResult::Filled);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderModified{.seq = SeqNum{5}, .id = OrderId{10}, .price = Price{10000},
                      .open_qty = Qty{12}, .arrival_time = Timestamp{9ns}, .side = Side::Buy,
                      .last = false},
        OrderRemoved{.seq = SeqNum{6}, .id = OrderId{10}, .side = Side::Buy, .price = Price{9998},
                     .open_qty = Qty{12}, .reason = RemoveReason::Modified, .last = false},
        trade(SeqNum{7}, TradeId{1}, OrderId{1}, Price{10000}, Qty{4}, Side::Buy),
        reduced(SeqNum{8}, OrderId{1}, Side::Sell, Price{10000}, Qty{6}, Qty{4}),
        trade(SeqNum{9}, TradeId{2}, OrderId{2}, Price{10000}, Qty{7}, Side::Buy),
        reduced(SeqNum{10}, OrderId{2}, Side::Sell, Price{10000}, Qty{18}, Qty{7}),
        trade(SeqNum{11}, TradeId{3}, OrderId{3}, Price{10000}, Qty{1}, Side::Buy),
        reduced(SeqNum{12}, OrderId{3}, Side::Sell, Price{10000}, Qty{4}, Qty{1}),
        OrderEnded{.seq = SeqNum{13}, .id = OrderId{10}, .unfilled_qty = Qty{0},
                   .reason = EndReason::Filled, .last = true}
    ));
    EXPECT_FALSE(book.find_order(OrderId{10}).has_value());
    EXPECT_EQ(book.best_bid(), std::nullopt);
    expect_sound(book);
}

// ---------- Setup ----------

// Time priority stays the default: on a book built with no settings, the same buy of 12 takes 10
// from A (the oldest, removed) and 2 from B.
TEST_F(ProRataBook, TimePriorityIsTheDefault) {
    OrderBook venue{recorder};
    rest_level(venue, Side::Sell);

    EXPECT_EQ(venue.submit_order(taker(Side::Buy, Price{10000}, Qty{12})), SubmitResult::Filled);

    EXPECT_THAT(recorder.events, ElementsAre(
        accepted(SeqNum{4}, Side::Buy, Price{10000}, Qty{12}),
        trade(SeqNum{5}, TradeId{1}, OrderId{1}, Price{10000}, Qty{10}, Side::Buy),
        removed(SeqNum{6}, OrderId{1}, Side::Sell, Price{10000}, Qty{10}),
        trade(SeqNum{7}, TradeId{2}, OrderId{2}, Price{10000}, Qty{2}, Side::Buy),
        reduced(SeqNum{8}, OrderId{2}, Side::Sell, Price{10000}, Qty{23}, Qty{2}),
        OrderEnded{.seq = SeqNum{9}, .id = OrderId{10}, .unfilled_qty = Qty{0},
                   .reason = EndReason::Filled, .last = true}
    ));
    EXPECT_EQ(BookConfig{}.match_rule, MatchRule::Fifo);
    EXPECT_EQ(BookConfig{}.pro_rata_minimum, Qty{1});
    expect_sound(venue);
}

// A minimum of 0 behaves like 1: a share under 1 is already 0, so an order is never sent a trade
// for 0 lots. Buy 12 gives the same 4, 7, 1 as case 1. (A negative minimum cannot be built: Qty
// is never negative.)
TEST_F(ProRataBook, AMinimumOfZeroBehavesLikeOne) {
    OrderBook venue{recorder, BookConfig{.match_rule = MatchRule::ProRata,
                                         .pro_rata_minimum = Qty{0}}};
    rest_level(venue, Side::Sell);

    EXPECT_EQ(venue.submit_order(taker(Side::Buy, Price{10000}, Qty{12})), SubmitResult::Filled);

    EXPECT_THAT(recorder.events, ElementsAre(
        accepted(SeqNum{4}, Side::Buy, Price{10000}, Qty{12}),
        trade(SeqNum{5}, TradeId{1}, OrderId{1}, Price{10000}, Qty{4}, Side::Buy),
        reduced(SeqNum{6}, OrderId{1}, Side::Sell, Price{10000}, Qty{6}, Qty{4}),
        trade(SeqNum{7}, TradeId{2}, OrderId{2}, Price{10000}, Qty{7}, Side::Buy),
        reduced(SeqNum{8}, OrderId{2}, Side::Sell, Price{10000}, Qty{18}, Qty{7}),
        trade(SeqNum{9}, TradeId{3}, OrderId{3}, Price{10000}, Qty{1}, Side::Buy),
        reduced(SeqNum{10}, OrderId{3}, Side::Sell, Price{10000}, Qty{4}, Qty{1}),
        OrderEnded{.seq = SeqNum{11}, .id = OrderId{10}, .unfilled_qty = Qty{0},
                   .reason = EndReason::Filled, .last = true}
    ));
    expect_sound(venue);
}

// ---------- Self-match: the four modes on Eurex's level (buy 200 at 10000) ----------

// M is anywhere on the level, so nobody there trades, though time priority would have filled the
// buy from A and B without ever reaching M. The level is untouched.
TEST_F(ProRataBook, CancelNewestStopsTheTakerAtALevelHoldingAnOwnOrder) {
    rest_eurex_level(book);

    EXPECT_EQ(book.submit_order(taker(Side::Buy, Price{10000}, Qty{200}, TimeInForce::GFD,
                                      SelfMatchMode::CancelNewest)),
              SubmitResult::Cancelled);

    EXPECT_THAT(recorder.events, ElementsAre(
        accepted(SeqNum{4}, Side::Buy, Price{10000}, Qty{200}),
        ended(SeqNum{5}, Qty{200}, EndReason::SelfMatch)
    ));
    EXPECT_EQ(book.depth_at(Side::Sell, Price{10000}), Qty{350});
    expect_sound(book);
}

// M is removed first; then 200 is shared over A 100 and B 200: floors 66 and 133, the 1 left to
// A: 67 and 133 (Eurex p. 139).
TEST_F(ProRataBook, CancelOldestRemovesTheOwnOrderThenSharesTheRest) {
    rest_eurex_level(book);

    EXPECT_EQ(book.submit_order(taker(Side::Buy, Price{10000}, Qty{200}, TimeInForce::GFD,
                                      SelfMatchMode::CancelOldest)),
              SubmitResult::Filled);

    EXPECT_THAT(recorder.events, ElementsAre(
        accepted(SeqNum{4}, Side::Buy, Price{10000}, Qty{200}),
        removed_self(SeqNum{5}, OrderId{3}, Side::Sell, Price{10000}, Qty{50}),
        trade(SeqNum{6}, TradeId{1}, OrderId{1}, Price{10000}, Qty{67}, Side::Buy),
        reduced(SeqNum{7}, OrderId{1}, Side::Sell, Price{10000}, Qty{33}, Qty{67}),
        trade(SeqNum{8}, TradeId{2}, OrderId{2}, Price{10000}, Qty{133}, Side::Buy),
        reduced(SeqNum{9}, OrderId{2}, Side::Sell, Price{10000}, Qty{67}, Qty{133}),
        ended(SeqNum{10}, Qty{0}, EndReason::Filled)
    ));
    EXPECT_FALSE(book.find_order(OrderId{3}).has_value());
    EXPECT_EQ(book.depth_at(Side::Sell, Price{10000}), Qty{100});
    expect_sound(book);
}

// M (the oldest own order) and the taker are cancelled; A and B do not trade.
TEST_F(ProRataBook, CancelBothRemovesTheOwnOrderAndStopsTheTaker) {
    rest_eurex_level(book);

    EXPECT_EQ(book.submit_order(taker(Side::Buy, Price{10000}, Qty{200}, TimeInForce::GFD,
                                      SelfMatchMode::CancelBoth)),
              SubmitResult::Cancelled);

    EXPECT_THAT(recorder.events, ElementsAre(
        accepted(SeqNum{4}, Side::Buy, Price{10000}, Qty{200}),
        removed_self(SeqNum{5}, OrderId{3}, Side::Sell, Price{10000}, Qty{50}),
        ended(SeqNum{6}, Qty{200}, EndReason::SelfMatch)
    ));
    EXPECT_EQ(book.depth_at(Side::Sell, Price{10000}), Qty{300});
    expect_sound(book);
}

// M's 50 cancel out 50 of the taker with no trade (M is used up, so removed); the other 150 are
// shared over A 100 and B 200: 50 and 100 (Eurex p. 137). Something traded, so Filled.
TEST_F(ProRataBook, DecrementCancelsOutTheOwnOrderThenSharesTheRest) {
    rest_eurex_level(book);

    EXPECT_EQ(book.submit_order(taker(Side::Buy, Price{10000}, Qty{200}, TimeInForce::GFD,
                                      SelfMatchMode::Decrement)),
              SubmitResult::Filled);

    EXPECT_THAT(recorder.events, ElementsAre(
        accepted(SeqNum{4}, Side::Buy, Price{10000}, Qty{200}),
        removed_self(SeqNum{5}, OrderId{3}, Side::Sell, Price{10000}, Qty{50}),
        trade(SeqNum{6}, TradeId{1}, OrderId{1}, Price{10000}, Qty{50}, Side::Buy),
        reduced(SeqNum{7}, OrderId{1}, Side::Sell, Price{10000}, Qty{50}, Qty{50}),
        trade(SeqNum{8}, TradeId{2}, OrderId{2}, Price{10000}, Qty{100}, Side::Buy),
        reduced(SeqNum{9}, OrderId{2}, Side::Sell, Price{10000}, Qty{100}, Qty{100}),
        ended(SeqNum{10}, Qty{0}, EndReason::Filled)
    ));
    EXPECT_EQ(book.depth_at(Side::Sell, Price{10000}), Qty{150});
    expect_sound(book);
}

// The book's default applies when the request names no mode: the same events as CancelOldest.
TEST_F(ProRataBook, TheBooksSelfMatchDefaultAppliesUnderProRata) {
    OrderBook venue{recorder, BookConfig{.self_match_default = SelfMatchMode::CancelOldest,
                                         .match_rule = MatchRule::ProRata}};
    rest_eurex_level(venue);

    EXPECT_EQ(venue.submit_order(taker(Side::Buy, Price{10000}, Qty{200})), SubmitResult::Filled);

    EXPECT_THAT(recorder.events, ElementsAre(
        accepted(SeqNum{4}, Side::Buy, Price{10000}, Qty{200}),
        removed_self(SeqNum{5}, OrderId{3}, Side::Sell, Price{10000}, Qty{50}),
        trade(SeqNum{6}, TradeId{1}, OrderId{1}, Price{10000}, Qty{67}, Side::Buy),
        reduced(SeqNum{7}, OrderId{1}, Side::Sell, Price{10000}, Qty{33}, Qty{67}),
        trade(SeqNum{8}, TradeId{2}, OrderId{2}, Price{10000}, Qty{133}, Side::Buy),
        reduced(SeqNum{9}, OrderId{2}, Side::Sell, Price{10000}, Qty{67}, Qty{133}),
        ended(SeqNum{10}, Qty{0}, EndReason::Filled)
    ));
    expect_sound(venue);
}

// ---------- Self-match: two own orders (A 100, M1 30, M2 20; buy 40) ----------

// Both own orders go, oldest first; A alone takes all 40.
TEST_F(ProRataBook, CancelOldestRemovesEveryOwnOrderAtTheLevel) {
    rest_two_own(book);

    EXPECT_EQ(book.submit_order(taker(Side::Buy, Price{10000}, Qty{40}, TimeInForce::GFD,
                                      SelfMatchMode::CancelOldest)),
              SubmitResult::Filled);

    EXPECT_THAT(recorder.events, ElementsAre(
        accepted(SeqNum{4}, Side::Buy, Price{10000}, Qty{40}),
        removed_self(SeqNum{5}, OrderId{2}, Side::Sell, Price{10000}, Qty{30}),
        removed_self(SeqNum{6}, OrderId{3}, Side::Sell, Price{10000}, Qty{20}),
        trade(SeqNum{7}, TradeId{1}, OrderId{1}, Price{10000}, Qty{40}, Side::Buy),
        reduced(SeqNum{8}, OrderId{1}, Side::Sell, Price{10000}, Qty{60}, Qty{40}),
        ended(SeqNum{9}, Qty{0}, EndReason::Filled)
    ));
    expect_sound(book);
}

// Only the oldest own order (M1) goes with the taker; M2 stays (NYSE's rule, R0271).
TEST_F(ProRataBook, CancelBothRemovesOnlyTheOldestOwnOrder) {
    rest_two_own(book);

    EXPECT_EQ(book.submit_order(taker(Side::Buy, Price{10000}, Qty{40}, TimeInForce::GFD,
                                      SelfMatchMode::CancelBoth)),
              SubmitResult::Cancelled);

    EXPECT_THAT(recorder.events, ElementsAre(
        accepted(SeqNum{4}, Side::Buy, Price{10000}, Qty{40}),
        removed_self(SeqNum{5}, OrderId{2}, Side::Sell, Price{10000}, Qty{30}),
        ended(SeqNum{6}, Qty{40}, EndReason::SelfMatch)
    ));
    EXPECT_EQ(book.find_order(OrderId{3})->open_qty, Qty{20});
    EXPECT_EQ(book.find_order(OrderId{1})->open_qty, Qty{100});
    expect_sound(book);
}

// Oldest first: M1's 30 cancel out 30 (M1 removed), then 10 of M2 (M2 keeps 10). The taker is used
// up with nothing traded: stopped by the self-match, unfilled 0, Cancelled. A is untouched.
TEST_F(ProRataBook, DecrementWorksThroughOwnOrdersOldestFirst) {
    rest_two_own(book);

    EXPECT_EQ(book.submit_order(taker(Side::Buy, Price{10000}, Qty{40}, TimeInForce::GFD,
                                      SelfMatchMode::Decrement)),
              SubmitResult::Cancelled);

    EXPECT_THAT(recorder.events, ElementsAre(
        accepted(SeqNum{4}, Side::Buy, Price{10000}, Qty{40}),
        removed_self(SeqNum{5}, OrderId{2}, Side::Sell, Price{10000}, Qty{30}),
        reduced_self(SeqNum{6}, OrderId{3}, Side::Sell, Price{10000}, Qty{10}, Qty{10}),
        ended(SeqNum{7}, Qty{0}, EndReason::SelfMatch)
    ));
    EXPECT_EQ(book.find_order(OrderId{1})->open_qty, Qty{100});
    expect_sound(book);
}

// ---------- Self-match: edges ----------

// M's share of a buy of 10 would be floor(1 x 10 / 101) = 0, but it is on the level, so it counts.
TEST_F(ProRataBook, AnOwnOrderWhoseShareWouldBeZeroStillCounts) {
    rest(book, OrderId{1}, Side::Sell, Price{10000}, Qty{100}, Timestamp{1ns});
    rest_own(book, OrderId{2}, Side::Sell, Price{10000}, Qty{1}, Timestamp{2ns});

    EXPECT_EQ(book.submit_order(taker(Side::Buy, Price{10000}, Qty{10}, TimeInForce::GFD,
                                      SelfMatchMode::CancelNewest)),
              SubmitResult::Cancelled);

    EXPECT_THAT(recorder.events, ElementsAre(
        accepted(SeqNum{3}, Side::Buy, Price{10000}, Qty{10}),
        ended(SeqNum{4}, Qty{10}, EndReason::SelfMatch)
    ));
    expect_sound(book);
}

// The same level under CancelOldest: M goes although it would have got nothing (R0164 does the
// same); A takes all 10.
TEST_F(ProRataBook, CancelOldestRemovesAnOwnOrderWhoseShareWouldBeZero) {
    rest(book, OrderId{1}, Side::Sell, Price{10000}, Qty{100}, Timestamp{1ns});
    rest_own(book, OrderId{2}, Side::Sell, Price{10000}, Qty{1}, Timestamp{2ns});

    EXPECT_EQ(book.submit_order(taker(Side::Buy, Price{10000}, Qty{10}, TimeInForce::GFD,
                                      SelfMatchMode::CancelOldest)),
              SubmitResult::Filled);

    EXPECT_THAT(recorder.events, ElementsAre(
        accepted(SeqNum{3}, Side::Buy, Price{10000}, Qty{10}),
        removed_self(SeqNum{4}, OrderId{2}, Side::Sell, Price{10000}, Qty{1}),
        trade(SeqNum{5}, TradeId{1}, OrderId{1}, Price{10000}, Qty{10}, Side::Buy),
        reduced(SeqNum{6}, OrderId{1}, Side::Sell, Price{10000}, Qty{90}, Qty{10}),
        ended(SeqNum{7}, Qty{0}, EndReason::Filled)
    ));
    expect_sound(book);
}

// A level of only own orders: removing M erases the level, and the taker moves on to D at 10001.
TEST_F(ProRataBook, CancelOldestEmptyingALevelMovesToTheNext) {
    rest_own(book, OrderId{1}, Side::Sell, Price{10000}, Qty{20}, Timestamp{1ns});
    rest(book, OrderId{2}, Side::Sell, Price{10001}, Qty{30}, Timestamp{2ns});

    EXPECT_EQ(book.submit_order(taker(Side::Buy, Price{10001}, Qty{25}, TimeInForce::GFD,
                                      SelfMatchMode::CancelOldest)),
              SubmitResult::Filled);

    EXPECT_THAT(recorder.events, ElementsAre(
        accepted(SeqNum{3}, Side::Buy, Price{10001}, Qty{25}),
        removed_self(SeqNum{4}, OrderId{1}, Side::Sell, Price{10000}, Qty{20}),
        trade(SeqNum{5}, TradeId{1}, OrderId{2}, Price{10001}, Qty{25}, Side::Buy),
        reduced(SeqNum{6}, OrderId{2}, Side::Sell, Price{10001}, Qty{5}, Qty{25}),
        ended(SeqNum{7}, Qty{0}, EndReason::Filled)
    ));
    EXPECT_EQ(book.best_ask(), Price{10001});
    expect_sound(book);
}

// The same under Decrement: M's 20 cancel out 20 of the 25 and erase the level; D takes the last 5.
TEST_F(ProRataBook, DecrementEmptyingALevelMovesToTheNext) {
    rest_own(book, OrderId{1}, Side::Sell, Price{10000}, Qty{20}, Timestamp{1ns});
    rest(book, OrderId{2}, Side::Sell, Price{10001}, Qty{30}, Timestamp{2ns});

    EXPECT_EQ(book.submit_order(taker(Side::Buy, Price{10001}, Qty{25}, TimeInForce::GFD,
                                      SelfMatchMode::Decrement)),
              SubmitResult::Filled);

    EXPECT_THAT(recorder.events, ElementsAre(
        accepted(SeqNum{3}, Side::Buy, Price{10001}, Qty{25}),
        removed_self(SeqNum{4}, OrderId{1}, Side::Sell, Price{10000}, Qty{20}),
        trade(SeqNum{5}, TradeId{1}, OrderId{2}, Price{10001}, Qty{5}, Side::Buy),
        reduced(SeqNum{6}, OrderId{2}, Side::Sell, Price{10001}, Qty{25}, Qty{5}),
        ended(SeqNum{7}, Qty{0}, EndReason::Filled)
    ));
    expect_sound(book);
}

// Trades at an earlier level stand: D (id 1) 30 at 10000 trades whole, then Eurex's level at 10001
// holds M (id 4), so the other 20 are cancelled.
TEST_F(ProRataBook, TradesAtAnEarlierLevelStand) {
    rest(book, OrderId{1}, Side::Sell, Price{10000}, Qty{30}, Timestamp{1ns});
    rest(book, OrderId{2}, Side::Sell, Price{10001}, Qty{100}, Timestamp{2ns});
    rest(book, OrderId{3}, Side::Sell, Price{10001}, Qty{200}, Timestamp{3ns});
    rest_own(book, OrderId{4}, Side::Sell, Price{10001}, Qty{50}, Timestamp{4ns});

    EXPECT_EQ(book.submit_order(taker(Side::Buy, Price{10001}, Qty{50}, TimeInForce::GFD,
                                      SelfMatchMode::CancelNewest)),
              SubmitResult::Cancelled);

    EXPECT_THAT(recorder.events, ElementsAre(
        accepted(SeqNum{5}, Side::Buy, Price{10001}, Qty{50}),
        trade(SeqNum{6}, TradeId{1}, OrderId{1}, Price{10000}, Qty{30}, Side::Buy),
        removed(SeqNum{7}, OrderId{1}, Side::Sell, Price{10000}, Qty{30}),
        ended(SeqNum{8}, Qty{20}, EndReason::SelfMatch)
    ));
    EXPECT_EQ(book.depth_at(Side::Sell, Price{10001}), Qty{350});
    expect_sound(book);
}

// A feed order has no owner, so it is never a self-match: A 100 and the feed's F 50 share 30 as
// 20 and 10.
TEST_F(ProRataBook, AFeedOrderIsNeverASelfMatch) {
    rest(book, OrderId{1}, Side::Sell, Price{10000}, Qty{100}, Timestamp{1ns});
    rest_feed(book, OrderId{2}, Side::Sell, Price{10000}, Qty{50}, Timestamp{2ns});

    EXPECT_EQ(book.submit_order(taker(Side::Buy, Price{10000}, Qty{30}, TimeInForce::GFD,
                                      SelfMatchMode::CancelNewest)),
              SubmitResult::Filled);

    EXPECT_THAT(recorder.events, ElementsAre(
        accepted(SeqNum{3}, Side::Buy, Price{10000}, Qty{30}),
        trade(SeqNum{4}, TradeId{1}, OrderId{1}, Price{10000}, Qty{20}, Side::Buy),
        reduced(SeqNum{5}, OrderId{1}, Side::Sell, Price{10000}, Qty{80}, Qty{20}),
        trade(SeqNum{6}, TradeId{2}, OrderId{2}, Price{10000}, Qty{10}, Side::Buy),
        reduced(SeqNum{7}, OrderId{2}, Side::Sell, Price{10000}, Qty{40}, Qty{10}),
        ended(SeqNum{8}, Qty{0}, EndReason::Filled)
    ));
    expect_sound(book);
}

// With no mode anywhere, the firm trades with itself: 200 over 100/200/50, floors 57, 114, 28
// (sum 199), the 1 left to A: 58, 114, 28.
TEST_F(ProRataBook, WithNoModeOwnOrdersTradeLikeAnyOther) {
    rest_eurex_level(book);

    EXPECT_EQ(book.submit_order(taker(Side::Buy, Price{10000}, Qty{200})), SubmitResult::Filled);

    EXPECT_THAT(recorder.events, ElementsAre(
        accepted(SeqNum{4}, Side::Buy, Price{10000}, Qty{200}),
        trade(SeqNum{5}, TradeId{1}, OrderId{1}, Price{10000}, Qty{58}, Side::Buy),
        reduced(SeqNum{6}, OrderId{1}, Side::Sell, Price{10000}, Qty{42}, Qty{58}),
        trade(SeqNum{7}, TradeId{2}, OrderId{2}, Price{10000}, Qty{114}, Side::Buy),
        reduced(SeqNum{8}, OrderId{2}, Side::Sell, Price{10000}, Qty{86}, Qty{114}),
        trade(SeqNum{9}, TradeId{3}, OrderId{3}, Price{10000}, Qty{28}, Side::Buy),
        reduced(SeqNum{10}, OrderId{3}, Side::Sell, Price{10000}, Qty{22}, Qty{28}),
        ended(SeqNum{11}, Qty{0}, EndReason::Filled)
    ));
    expect_sound(book);
}

// The firm's bid #10, 200 at 9998 (sequence number 4), moves up to 10000 under CancelNewest: it
// leaves its old place, meets M on the level and is cancelled; nobody trades.
TEST_F(ProRataBook, ACrossingModifyIsPreventedUnderProRata) {
    rest_eurex_level(book);
    rest_own(book, OrderId{10}, Side::Buy, Price{9998}, Qty{200}, Timestamp{4ns});

    EXPECT_EQ(book.modify_order({.id = OrderId{10}, .owner = test_owner, .price = Price{10000},
                                 .total_qty = Qty{200}, .arrival_time = Timestamp{9ns},
                                 .self_match = SelfMatchMode::CancelNewest}),
              ModifyResult::Cancelled);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderModified{.seq = SeqNum{5}, .id = OrderId{10}, .price = Price{10000},
                      .open_qty = Qty{200}, .arrival_time = Timestamp{9ns}, .side = Side::Buy,
                      .last = false},
        OrderRemoved{.seq = SeqNum{6}, .id = OrderId{10}, .side = Side::Buy, .price = Price{9998},
                     .open_qty = Qty{200}, .reason = RemoveReason::Modified, .last = false},
        ended(SeqNum{7}, Qty{200}, EndReason::SelfMatch)
    ));
    EXPECT_EQ(book.depth_at(Side::Sell, Price{10000}), Qty{350});
    expect_sound(book);
}

// ---------- Self-match and FOK: nothing at a level holding an own order counts ----------

// Time priority would count A and B (300) before reaching M and say yes; under pro-rata nobody at
// the level would trade, so the FOK is killed untouched.
TEST_F(ProRataBook, AFokUnderCancelNewestIsKilledAtALevelHoldingAnOwnOrder) {
    rest_eurex_level(book);

    EXPECT_EQ(book.submit_order(taker(Side::Buy, Price{10000}, Qty{200}, TimeInForce::FOK,
                                      SelfMatchMode::CancelNewest)),
              SubmitResult::Cancelled);

    EXPECT_THAT(recorder.events, ElementsAre(
        accepted(SeqNum{4}, Side::Buy, Price{10000}, Qty{200}, TimeInForce::FOK),
        ended(SeqNum{5}, Qty{200}, EndReason::InsufficientQty)
    ));
    EXPECT_EQ(book.depth_at(Side::Sell, Price{10000}), Qty{350});
    expect_sound(book);
}

TEST_F(ProRataBook, AFokUnderCancelBothIsKilledAtALevelHoldingAnOwnOrder) {
    rest_eurex_level(book);

    EXPECT_EQ(book.submit_order(taker(Side::Buy, Price{10000}, Qty{200}, TimeInForce::FOK,
                                      SelfMatchMode::CancelBoth)),
              SubmitResult::Cancelled);

    EXPECT_THAT(recorder.events, ElementsAre(
        accepted(SeqNum{4}, Side::Buy, Price{10000}, Qty{200}, TimeInForce::FOK),
        ended(SeqNum{5}, Qty{200}, EndReason::InsufficientQty)
    ));
    expect_sound(book);
}

TEST_F(ProRataBook, AFokUnderDecrementIsKilledAtALevelHoldingAnOwnOrder) {
    rest_eurex_level(book);

    EXPECT_EQ(book.submit_order(taker(Side::Buy, Price{10000}, Qty{200}, TimeInForce::FOK,
                                      SelfMatchMode::Decrement)),
              SubmitResult::Cancelled);

    EXPECT_THAT(recorder.events, ElementsAre(
        accepted(SeqNum{4}, Side::Buy, Price{10000}, Qty{200}, TimeInForce::FOK),
        ended(SeqNum{5}, Qty{200}, EndReason::InsufficientQty)
    ));
    expect_sound(book);
}

// Under CancelOldest the own order is not counted: A and B (300) cover 200, so the FOK fills with
// the same events as the plain CancelOldest case.
TEST_F(ProRataBook, AFokUnderCancelOldestCountsTheOthersAndFills) {
    rest_eurex_level(book);

    EXPECT_EQ(book.submit_order(taker(Side::Buy, Price{10000}, Qty{200}, TimeInForce::FOK,
                                      SelfMatchMode::CancelOldest)),
              SubmitResult::Filled);

    EXPECT_THAT(recorder.events, ElementsAre(
        accepted(SeqNum{4}, Side::Buy, Price{10000}, Qty{200}, TimeInForce::FOK),
        removed_self(SeqNum{5}, OrderId{3}, Side::Sell, Price{10000}, Qty{50}),
        trade(SeqNum{6}, TradeId{1}, OrderId{1}, Price{10000}, Qty{67}, Side::Buy),
        reduced(SeqNum{7}, OrderId{1}, Side::Sell, Price{10000}, Qty{33}, Qty{67}),
        trade(SeqNum{8}, TradeId{2}, OrderId{2}, Price{10000}, Qty{133}, Side::Buy),
        reduced(SeqNum{9}, OrderId{2}, Side::Sell, Price{10000}, Qty{67}, Qty{133}),
        ended(SeqNum{10}, Qty{0}, EndReason::Filled)
    ));
    expect_sound(book);
}

// An own order at a level the FOK never needs does not matter: D (id 1) 30 at 10000 covers a FOK
// of 30, and Eurex's level at 10001 is never reached.
TEST_F(ProRataBook, AFokFilledBeforeTheOwnOrdersLevelIsNotKilled) {
    rest(book, OrderId{1}, Side::Sell, Price{10000}, Qty{30}, Timestamp{1ns});
    rest(book, OrderId{2}, Side::Sell, Price{10001}, Qty{100}, Timestamp{2ns});
    rest(book, OrderId{3}, Side::Sell, Price{10001}, Qty{200}, Timestamp{3ns});
    rest_own(book, OrderId{4}, Side::Sell, Price{10001}, Qty{50}, Timestamp{4ns});

    EXPECT_EQ(book.submit_order(taker(Side::Buy, Price{10001}, Qty{30}, TimeInForce::FOK,
                                      SelfMatchMode::CancelNewest)),
              SubmitResult::Filled);

    EXPECT_THAT(recorder.events, ElementsAre(
        accepted(SeqNum{5}, Side::Buy, Price{10001}, Qty{30}, TimeInForce::FOK),
        trade(SeqNum{6}, TradeId{1}, OrderId{1}, Price{10000}, Qty{30}, Side::Buy),
        removed(SeqNum{7}, OrderId{1}, Side::Sell, Price{10000}, Qty{30}),
        ended(SeqNum{8}, Qty{0}, EndReason::Filled)
    ));
    expect_sound(book);
}
