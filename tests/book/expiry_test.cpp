// expire_orders: the end-of-day call that removes orders whose validity has run out
// (decision 0027, step 3.10b).
//
// Every expected event list below is worked by hand from these rules:
// - the caller names the next trading date; the book never reads a clock;
// - every resting GFD order expires, and every GTD order whose date is BEFORE the next trading
//   date; a GTD order dated on the next trading date (or later) stays;
// - GTC orders never expire here, including every order added from a feed;
// - each expired order sends OrderRemoved with what was still open and the reason Expired;
// - events go in book order: bids best price first, then asks best price first, oldest first
//   within each level (our choice, for determinism; 0027);
// - the final event of the call has last = true; nothing due means no events at all;
// - the call returns how many orders it removed.

#include <chrono>
#include <cstddef>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "orderbook/book/order_book.hpp"
#include "test_utils.hpp"

using namespace std::chrono_literals;
using namespace orderbook::core;
using orderbook::book::EndReason;
using orderbook::book::OrderEnded;
using orderbook::book::OrderRemoved;
using orderbook::book::OrderRequest;
using orderbook::book::RemoveReason;
using orderbook::book::SubmitResult;
using orderbook::book::TimeInForce;

using ::testing::ElementsAre;
using ::testing::IsEmpty;
using test_utils::test_owner;

namespace {

constexpr MarketDate date(int y, unsigned m, unsigned d) {
    return MarketDate{std::chrono::year{y}, std::chrono::month{m}, std::chrono::day{d}};
}

// Monday 14 to Monday 21 December 2026; 19 and 20 are a weekend.
constexpr MarketDate monday_14 = date(2026, 12, 14);
constexpr MarketDate tuesday_15 = date(2026, 12, 15);
constexpr MarketDate friday_18 = date(2026, 12, 18);
constexpr MarketDate monday_21 = date(2026, 12, 21);

}  // namespace

class ExpiryBook : public test_utils::MatchingBook {
protected:
    // Rests an order through submit_order (so it keeps its time in force), then forgets its
    // two events (OrderAccepted, OrderAdded). The sequence number still moves on by two.
    void rest_order(const OrderRequest& request) {
        ASSERT_EQ(book.submit_order(request), SubmitResult::Rested);
        recorder.events.clear();
    }

    OrderRequest gfd(OrderId id, Side side, Price price, Qty qty, Timestamp time) {
        return {.id = id, .owner = test_owner, .side = side, .price = price, .total_qty = qty,
                .arrival_time = time, .time_in_force = TimeInForce::GFD};
    }
    OrderRequest gtd(OrderId id, Side side, Price price, Qty qty, Timestamp time,
                     MarketDate expire_date) {
        return {.id = id, .owner = test_owner, .side = side, .price = price, .total_qty = qty,
                .arrival_time = time, .time_in_force = TimeInForce::GTD,
                .expire_date = expire_date};
    }

    // The shared book, seq 1-13 used by the setup (next event is seq 14):
    //   bids 18740: #1 GFD (10), #2 GTD Fri 18 (20), #3 GTC from the feed (30)
    //   bids 18735: #4 GFD (40)
    //   asks 18750: #5 GTD Mon 14 (50), #7 GFD (70)
    //   asks 18755: #6 GFD (60)
    void rest_mixed_book() {
        rest_order(gfd(OrderId{1}, Side::Buy, Price{18740}, Qty{10}, Timestamp{1ns}));
        rest_order(gtd(OrderId{2}, Side::Buy, Price{18740}, Qty{20}, Timestamp{2ns}, friday_18));
        rest(OrderId{3}, Side::Buy, Price{18740}, Qty{30}, Timestamp{3ns});
        rest_order(gfd(OrderId{4}, Side::Buy, Price{18735}, Qty{40}, Timestamp{4ns}));
        rest_order(gtd(OrderId{5}, Side::Sell, Price{18750}, Qty{50}, Timestamp{5ns}, monday_14));
        rest_order(gfd(OrderId{6}, Side::Sell, Price{18755}, Qty{60}, Timestamp{6ns}));
        rest_order(gfd(OrderId{7}, Side::Sell, Price{18750}, Qty{70}, Timestamp{7ns}));
    }
};

// ---------- What expires, and in what order ----------

// Closing Monday 14 (next trading date Tuesday 15): every GFD order and the GTD dated Monday 14
// go; the GTD dated Friday 18 and the GTC stay. Bids first (18740 then 18735), then asks
// (18750 then 18755), oldest first within 18750 (#5 before #7).
TEST_F(ExpiryBook, ExpiresGfdAndDueGtdInBookOrder) {
    rest_mixed_book();

    EXPECT_EQ(book.expire_orders(tuesday_15), std::size_t{5});

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderRemoved{.seq = SeqNum{14}, .id = OrderId{1}, .side = Side::Buy,
                     .price = Price{18740}, .open_qty = Qty{10},
                     .reason = RemoveReason::Expired, .last = false},
        OrderRemoved{.seq = SeqNum{15}, .id = OrderId{4}, .side = Side::Buy,
                     .price = Price{18735}, .open_qty = Qty{40},
                     .reason = RemoveReason::Expired, .last = false},
        OrderRemoved{.seq = SeqNum{16}, .id = OrderId{5}, .side = Side::Sell,
                     .price = Price{18750}, .open_qty = Qty{50},
                     .reason = RemoveReason::Expired, .last = false},
        OrderRemoved{.seq = SeqNum{17}, .id = OrderId{7}, .side = Side::Sell,
                     .price = Price{18750}, .open_qty = Qty{70},
                     .reason = RemoveReason::Expired, .last = false},
        OrderRemoved{.seq = SeqNum{18}, .id = OrderId{6}, .side = Side::Sell,
                     .price = Price{18755}, .open_qty = Qty{60},
                     .reason = RemoveReason::Expired, .last = true}
    ));

    // What is left: #2 and #3 at 18740; the 18735 level and every ask are gone.
    EXPECT_EQ(book.best_bid(), Price{18740});
    EXPECT_EQ(book.depth_at(Side::Buy, Price{18740}), Qty{50});
    EXPECT_EQ(book.depth_at(Side::Buy, Price{18735}), Qty{0});
    EXPECT_FALSE(book.best_ask().has_value());
    EXPECT_TRUE(book.find_order(OrderId{2}).has_value());
    EXPECT_TRUE(book.find_order(OrderId{3}).has_value());
    EXPECT_FALSE(book.find_order(OrderId{1}).has_value());
    expect_sound_book();
}

// A GTD order dated on the next trading date is still valid that day: it stays.
TEST_F(ExpiryBook, GtdDatedOnTheNextTradingDateStays) {
    rest_order(gtd(OrderId{1}, Side::Buy, Price{18740}, Qty{10}, Timestamp{1ns}, friday_18));

    EXPECT_EQ(book.expire_orders(friday_18), std::size_t{0});

    EXPECT_THAT(recorder.events, IsEmpty());
    EXPECT_TRUE(book.find_order(OrderId{1}).has_value());
}

// Closing Friday 18 with the next trading date Monday 21 (the weekend is skipped by the caller's
// calendar): the GTD dated Friday 18 is before Monday 21, so it goes.
TEST_F(ExpiryBook, GtdDatedFridayExpiresWhenTheNextTradingDateIsMonday) {
    rest_order(gtd(OrderId{1}, Side::Buy, Price{18740}, Qty{10}, Timestamp{1ns}, friday_18));

    EXPECT_EQ(book.expire_orders(monday_21), std::size_t{1});

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderRemoved{.seq = SeqNum{3}, .id = OrderId{1}, .side = Side::Buy,
                     .price = Price{18740}, .open_qty = Qty{10},
                     .reason = RemoveReason::Expired, .last = true}
    ));
    EXPECT_FALSE(book.best_bid().has_value());
    expect_sound_book();
}

// A GTD order whose date passed some days ago (say the book was not closed in between)
// still goes: "before the next trading date" covers every earlier date.
TEST_F(ExpiryBook, GtdDatedLongBeforeExpires) {
    rest_order(gtd(OrderId{1}, Side::Buy, Price{18740}, Qty{10}, Timestamp{1ns}, monday_14));

    EXPECT_EQ(book.expire_orders(monday_21), std::size_t{1});
    EXPECT_FALSE(book.find_order(OrderId{1}).has_value());
}

// GTC orders, from a trader or from the feed, are never touched.
TEST_F(ExpiryBook, GtcOrdersNeverExpire) {
    rest_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy, .price = Price{18740},
                .total_qty = Qty{10}, .arrival_time = Timestamp{1ns},
                .time_in_force = TimeInForce::GTC});
    rest(OrderId{2}, Side::Sell, Price{18750}, Qty{20}, Timestamp{2ns});

    EXPECT_EQ(book.expire_orders(monday_21), std::size_t{0});

    EXPECT_THAT(recorder.events, IsEmpty());
    EXPECT_EQ(book.depth_at(Side::Buy, Price{18740}), Qty{10});
    EXPECT_EQ(book.depth_at(Side::Sell, Price{18750}), Qty{20});
}

// ---------- Nothing to do ----------

TEST_F(ExpiryBook, AnEmptyBookExpiresNothing) {
    EXPECT_EQ(book.expire_orders(tuesday_15), std::size_t{0});
    EXPECT_THAT(recorder.events, IsEmpty());
    expect_sound_book();
}

// A second call for the same date finds nothing left to expire.
TEST_F(ExpiryBook, ASecondCallForTheSameDateDoesNothing) {
    rest_mixed_book();
    ASSERT_EQ(book.expire_orders(tuesday_15), std::size_t{5});
    recorder.events.clear();

    EXPECT_EQ(book.expire_orders(tuesday_15), std::size_t{0});
    EXPECT_THAT(recorder.events, IsEmpty());
    expect_sound_book();
}

// ---------- Around trading ----------

// A partly filled GFD order expires with what is still open, not its original quantity.
TEST_F(ExpiryBook, APartlyFilledOrderExpiresWithWhatIsLeft) {
    rest_order(gfd(OrderId{1}, Side::Buy, Price{18740}, Qty{100}, Timestamp{1ns}));
    // A sell for 60 trades against it, leaving 40 (seq 3 accepted, 4 trade, 5 the maker reduced,
    // 6 the taker ended).
    ASSERT_EQ(book.submit_order({.id = OrderId{2}, .owner = test_owner, .side = Side::Sell,
                                 .price = Price{18740}, .total_qty = Qty{60},
                                 .arrival_time = Timestamp{2ns},
                                 .time_in_force = TimeInForce::IOC}),
              SubmitResult::Filled);
    recorder.events.clear();

    EXPECT_EQ(book.expire_orders(tuesday_15), std::size_t{1});

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderRemoved{.seq = SeqNum{7}, .id = OrderId{1}, .side = Side::Buy,
                     .price = Price{18740}, .open_qty = Qty{40},
                     .reason = RemoveReason::Expired, .last = true}
    ));
}

// A GFD order that filled completely has already left: expiry has nothing to do with it.
TEST_F(ExpiryBook, AFilledOrderIsNotExpiredLater) {
    rest_order(gfd(OrderId{1}, Side::Buy, Price{18740}, Qty{60}, Timestamp{1ns}));
    ASSERT_EQ(book.submit_order({.id = OrderId{2}, .owner = test_owner, .side = Side::Sell,
                                 .price = Price{18740}, .total_qty = Qty{60},
                                 .arrival_time = Timestamp{2ns},
                                 .time_in_force = TimeInForce::IOC}),
              SubmitResult::Filled);
    recorder.events.clear();

    EXPECT_EQ(book.expire_orders(tuesday_15), std::size_t{0});
    EXPECT_THAT(recorder.events, IsEmpty());
}

// After expiry the order is gone for good: a sell at its price finds nothing to trade with.
TEST_F(ExpiryBook, AnExpiredOrderCannotTrade) {
    rest_order(gfd(OrderId{1}, Side::Buy, Price{18740}, Qty{60}, Timestamp{1ns}));
    ASSERT_EQ(book.expire_orders(tuesday_15), std::size_t{1});
    recorder.events.clear();

    EXPECT_EQ(book.submit_order({.id = OrderId{2}, .owner = test_owner, .side = Side::Sell,
                                 .price = Price{18740}, .total_qty = Qty{60},
                                 .arrival_time = Timestamp{2ns},
                                 .time_in_force = TimeInForce::IOC}),
              SubmitResult::Cancelled);
    EXPECT_THAT(recorder.events.back(),
                ::testing::VariantWith<OrderEnded>(
                    OrderEnded{.seq = SeqNum{5}, .id = OrderId{2}, .unfilled_qty = Qty{60},
                               .reason = EndReason::NoLiquidity, .last = true}));
    expect_sound_book();
}

// The id of an expired order is free again, as after a cancel.
TEST_F(ExpiryBook, AnExpiredOrdersIdCanBeUsedAgain) {
    rest_order(gfd(OrderId{1}, Side::Buy, Price{18740}, Qty{60}, Timestamp{1ns}));
    ASSERT_EQ(book.expire_orders(tuesday_15), std::size_t{1});

    EXPECT_EQ(book.submit_order(gfd(OrderId{1}, Side::Buy, Price{18740}, Qty{60},
                                    Timestamp{2ns})),
              SubmitResult::Rested);
    expect_sound_book();
}

// ---------- A caller's mistake ----------

// The caller is the exchange's own end-of-day code, so a date that is not real is a bug in our
// code, not bad input: the book asserts (debug builds stop) rather than refusing. Without the
// check, no_market_date would expire every GFD order and no GTD order, silently.
TEST_F(ExpiryBook, ExpiryWithoutARealDateDies) {
    EXPECT_DEBUG_DEATH(static_cast<void>(book.expire_orders(no_market_date)),
                       "next trading date");
}

// An impossible date (30 February) is not a real date either.
TEST_F(ExpiryBook, ExpiryWithAnImpossibleDateDies) {
    EXPECT_DEBUG_DEATH(static_cast<void>(book.expire_orders(date(2027, 2, 30))),
                       "next trading date");
}
