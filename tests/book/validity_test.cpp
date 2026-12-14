// How long an order may rest (decision 0027, step 3.10a): GFD (good for day), GTC (good till
// cancelled) or GTD (good till date). This file checks what is stored and what is refused;
// expiry itself is step 3.10b.
//
// Every expected result below is worked by hand from these rules:
// - an expire date is a plain MarketDate (a date in the market's calendar); no_market_date
//   (year_month_day{}, never a real date) means "none";
// - a GTD order needs an expire date; no other time in force may carry one;
// - an expire date must be a real calendar date (30 February is not);
// - these checks come after the existing ones, so a missing price is reported first;
// - a refused request sends only OrderRejected, as every other refusal does;
// - a resting order keeps its time in force and expire date through partial fills and modifies;
// - orders added from a feed (apply_add) are stored as GTC with no date: feeds do not say how
//   long an order lives, and the venue deletes it itself;
// - OrderAccepted echoes the time in force and the date (no_market_date unless GTD). The plain
//   4-byte date fills OrderAccepted's spare bytes, so it stays 56 bytes (measured 2026-12-13).

#include <chrono>
#include <optional>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "orderbook/book/order_book.hpp"
#include "test_utils.hpp"

using namespace std::chrono_literals;
using namespace orderbook::core;
using orderbook::book::ModifyResult;
using orderbook::book::Operation;
using orderbook::book::Order;
using orderbook::book::OrderAccepted;
using orderbook::book::OrderAdded;
using orderbook::book::OrderRejected;
using orderbook::book::SubmitResult;
using orderbook::book::TimeInForce;

using ::testing::ElementsAre;
using test_utils::test_owner;

namespace {

// A date in the market's calendar, in the form the book stores it.
constexpr MarketDate date(int y, unsigned m, unsigned d) {
    return MarketDate{std::chrono::year{y}, std::chrono::month{m}, std::chrono::day{d}};
}

// A resting order's size is a choice: time in force and expire date fit its spare bytes (3.10a);
// the owner (decision 0029) grew it to 56. Growing it again needs a decision.
static_assert(sizeof(Order) <= 56, "a resting order must not grow past 56 bytes");
// The empty date is the standard library's empty value, which is never a real date.
static_assert(no_market_date == std::chrono::year_month_day{});
static_assert(!no_market_date.ok());

}  // namespace

class ValidityBook : public test_utils::MatchingBook {};

// ---------- What is stored ----------

// A GTD buy with a date rests, and the stored order keeps both its time in force and its date.
TEST_F(ValidityBook, AGtdOrderWithADateRestsAndKeepsItsDate) {
    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{18740}, .total_qty = Qty{50},
                                 .arrival_time = Timestamp{1ns}, .time_in_force = TimeInForce::GTD,
                                 .expire_date = date(2026, 12, 18)}),
              SubmitResult::Rested);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderAccepted{.seq = SeqNum{1}, .id = OrderId{1}, .price = Price{18740},
                      .total_qty = Qty{50}, .arrival_time = Timestamp{1ns}, .side = Side::Buy,
                      .time_in_force = TimeInForce::GTD, .last = false,
                      .expire_date = date(2026, 12, 18)},
        OrderAdded{.seq = SeqNum{2}, .id = OrderId{1}, .side = Side::Buy, .price = Price{18740},
                   .open_qty = Qty{50}, .last = true}
    ));
    const std::optional<Order> order = book.find_order(OrderId{1});
    ASSERT_TRUE(order.has_value());
    EXPECT_EQ(order->time_in_force, TimeInForce::GTD);
    EXPECT_EQ(order->expire_date, date(2026, 12, 18));
    expect_sound_book();
}

// GFD and GTC orders rest with their time in force and no date at all.
TEST_F(ValidityBook, GfdAndGtcOrdersRestWithNoDate) {
    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{18740}, .total_qty = Qty{50},
                                 .arrival_time = Timestamp{1ns},
                                 .time_in_force = TimeInForce::GFD}),
              SubmitResult::Rested);
    EXPECT_EQ(book.submit_order({.id = OrderId{2}, .owner = test_owner, .side = Side::Sell,
                                 .price = Price{18750}, .total_qty = Qty{30},
                                 .arrival_time = Timestamp{2ns},
                                 .time_in_force = TimeInForce::GTC}),
              SubmitResult::Rested);

    const std::optional<Order> gfd = book.find_order(OrderId{1});
    const std::optional<Order> gtc = book.find_order(OrderId{2});
    ASSERT_TRUE(gfd.has_value());
    ASSERT_TRUE(gtc.has_value());
    EXPECT_EQ(gfd->time_in_force, TimeInForce::GFD);
    EXPECT_EQ(gfd->expire_date, no_market_date);
    EXPECT_EQ(gtc->time_in_force, TimeInForce::GTC);
    EXPECT_EQ(gtc->expire_date, no_market_date);
    expect_sound_book();
}

// A GFD order's accepted event carries the empty date.
TEST_F(ValidityBook, AGfdOrdersAcceptedEventHasNoDate) {
    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{18740}, .total_qty = Qty{50},
                                 .arrival_time = Timestamp{1ns},
                                 .time_in_force = TimeInForce::GFD}),
              SubmitResult::Rested);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderAccepted{.seq = SeqNum{1}, .id = OrderId{1}, .price = Price{18740},
                      .total_qty = Qty{50}, .arrival_time = Timestamp{1ns}, .side = Side::Buy,
                      .time_in_force = TimeInForce::GFD, .last = false,
                      .expire_date = no_market_date},
        OrderAdded{.seq = SeqNum{2}, .id = OrderId{1}, .side = Side::Buy, .price = Price{18740},
                   .open_qty = Qty{50}, .last = true}
    ));
}

// A request that names no time in force rests as GFD with no date (the default, 0027).
TEST_F(ValidityBook, ARequestWithoutATimeInForceIsStoredAsGfd) {
    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{18740}, .total_qty = Qty{50},
                                 .arrival_time = Timestamp{1ns}}),
              SubmitResult::Rested);

    const std::optional<Order> order = book.find_order(OrderId{1});
    ASSERT_TRUE(order.has_value());
    EXPECT_EQ(order->time_in_force, TimeInForce::GFD);
    EXPECT_EQ(order->expire_date, no_market_date);
}

// A GTD buy for 100 meets 60 offered: 60 trade, and the 40 left rest still GTD with their date.
TEST_F(ValidityBook, WhatIsLeftOfAGtdOrderRestsWithItsDate) {
    rest(OrderId{10}, Side::Sell, Price{18745}, Qty{60}, Timestamp{1ns});

    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{18745}, .total_qty = Qty{100},
                                 .arrival_time = Timestamp{2ns}, .time_in_force = TimeInForce::GTD,
                                 .expire_date = date(2026, 12, 18)}),
              SubmitResult::PartiallyFilled);

    const std::optional<Order> order = book.find_order(OrderId{1});
    ASSERT_TRUE(order.has_value());
    EXPECT_EQ(order->open_qty, Qty{40});
    EXPECT_EQ(order->time_in_force, TimeInForce::GTD);
    EXPECT_EQ(order->expire_date, date(2026, 12, 18));
    expect_sound_book();
}

// A modify never changes how long an order lives (0027: no time in force change by modify),
// whether it keeps its place (smaller quantity) or loses it (new price).
TEST_F(ValidityBook, AModifyKeepsTheTimeInForceAndDate) {
    ASSERT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{18740}, .total_qty = Qty{50},
                                 .arrival_time = Timestamp{1ns}, .time_in_force = TimeInForce::GTD,
                                 .expire_date = date(2026, 12, 18)}),
              SubmitResult::Rested);

    EXPECT_EQ(book.modify_order({.id = OrderId{1}, .owner = test_owner, .price = Price{18740},
                                 .total_qty = Qty{40}, .arrival_time = Timestamp{2ns}}),
              ModifyResult::KeptPriority);
    std::optional<Order> order = book.find_order(OrderId{1});
    ASSERT_TRUE(order.has_value());
    EXPECT_EQ(order->time_in_force, TimeInForce::GTD);
    EXPECT_EQ(order->expire_date, date(2026, 12, 18));

    EXPECT_EQ(book.modify_order({.id = OrderId{1}, .owner = test_owner, .price = Price{18735},
                                 .total_qty = Qty{40}, .arrival_time = Timestamp{3ns}}),
              ModifyResult::LostPriority);
    order = book.find_order(OrderId{1});
    ASSERT_TRUE(order.has_value());
    EXPECT_EQ(order->time_in_force, TimeInForce::GTD);
    EXPECT_EQ(order->expire_date, date(2026, 12, 18));
    expect_sound_book();
}

// An order from a feed is stored as GTC with no date: the book never expires it (0027).
TEST_F(ValidityBook, AFeedOrderIsStoredAsGtcWithNoDate) {
    rest(OrderId{10}, Side::Sell, Price{18745}, Qty{60}, Timestamp{1ns});

    const std::optional<Order> order = book.find_order(OrderId{10});
    ASSERT_TRUE(order.has_value());
    EXPECT_EQ(order->time_in_force, TimeInForce::GTC);
    EXPECT_EQ(order->expire_date, no_market_date);
    expect_sound_book();
}

// ---------- What is refused ----------

// GTD with no date: refused, nothing accepted, nothing rests.
TEST_F(ValidityBook, AGtdOrderWithoutADateIsRefused) {
    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{18740}, .total_qty = Qty{50},
                                 .arrival_time = Timestamp{1ns},
                                 .time_in_force = TimeInForce::GTD}),
              SubmitResult::MissingExpireDate);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderRejected{.seq = SeqNum{1}, .operation = Operation::Submit, .id = OrderId{1},
                      .reason = SubmitResult::MissingExpireDate, .last = true}
    ));
    EXPECT_FALSE(book.find_order(OrderId{1}).has_value());
    expect_sound_book();
}

// GTD with the empty date written out is the same as no date: missing, not invalid.
TEST_F(ValidityBook, AGtdOrderWithTheEmptyDateIsMissingNotInvalid) {
    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{18740}, .total_qty = Qty{50},
                                 .arrival_time = Timestamp{1ns}, .time_in_force = TimeInForce::GTD,
                                 .expire_date = no_market_date}),
              SubmitResult::MissingExpireDate);
}

// A date on any order that is not GTD is refused: GFD, GTC and IOC alike.
TEST_F(ValidityBook, ADateOnAnOrderThatIsNotGtdIsRefused) {
    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{18740}, .total_qty = Qty{50},
                                 .arrival_time = Timestamp{1ns}, .time_in_force = TimeInForce::GFD,
                                 .expire_date = date(2026, 12, 18)}),
              SubmitResult::DateWithoutGtd);
    EXPECT_EQ(book.submit_order({.id = OrderId{2}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{18740}, .total_qty = Qty{50},
                                 .arrival_time = Timestamp{2ns}, .time_in_force = TimeInForce::GTC,
                                 .expire_date = date(2026, 12, 18)}),
              SubmitResult::DateWithoutGtd);
    EXPECT_EQ(book.submit_order({.id = OrderId{3}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{18740}, .total_qty = Qty{50},
                                 .arrival_time = Timestamp{3ns}, .time_in_force = TimeInForce::IOC,
                                 .expire_date = date(2026, 12, 18)}),
              SubmitResult::DateWithoutGtd);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderRejected{.seq = SeqNum{1}, .operation = Operation::Submit, .id = OrderId{1},
                      .reason = SubmitResult::DateWithoutGtd, .last = true},
        OrderRejected{.seq = SeqNum{2}, .operation = Operation::Submit, .id = OrderId{2},
                      .reason = SubmitResult::DateWithoutGtd, .last = true},
        OrderRejected{.seq = SeqNum{3}, .operation = Operation::Submit, .id = OrderId{3},
                      .reason = SubmitResult::DateWithoutGtd, .last = true}
    ));
    EXPECT_FALSE(book.best_bid().has_value());
    expect_sound_book();
}

// 30 February is not a date: refused.
TEST_F(ValidityBook, AnImpossibleDateIsRefused) {
    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{18740}, .total_qty = Qty{50},
                                 .arrival_time = Timestamp{1ns}, .time_in_force = TimeInForce::GTD,
                                 .expire_date = date(2027, 2, 30)}),
              SubmitResult::InvalidExpireDate);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderRejected{.seq = SeqNum{1}, .operation = Operation::Submit, .id = OrderId{1},
                      .reason = SubmitResult::InvalidExpireDate, .last = true}
    ));
    EXPECT_FALSE(book.find_order(OrderId{1}).has_value());
    expect_sound_book();
}

// Two things wrong at once: the price check comes first, so the refusal names the price.
TEST_F(ValidityBook, AMissingPriceIsReportedBeforeAMissingDate) {
    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                 .price = std::nullopt, .total_qty = Qty{50},
                                 .arrival_time = Timestamp{1ns},
                                 .time_in_force = TimeInForce::GTD}),
              SubmitResult::MissingPrice);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderRejected{.seq = SeqNum{1}, .operation = Operation::Submit, .id = OrderId{1},
                      .reason = SubmitResult::MissingPrice, .last = true}
    ));
}
