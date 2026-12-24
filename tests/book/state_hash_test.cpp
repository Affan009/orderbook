// state_hash: one number for everything that rests in a book, worked out from its snapshot.
//
// What goes into the hash, in this order (every item is one Fnv1a::add):
// - bids: the side (Buy, 0), the number of rows, then the rows;
// - asks: the side (Sell, 1), the number of rows, then the rows;
// - a row: its fields in the order OrderRow lists them; the expire date as year, month, day; the
//   arrival time as nanoseconds; an enum as its number.
//
// public_state_hash: the same for what a public feed shows. The sides and counts stay; a row is
// only its id, price and open quantity. A trader who rebuilt the book from the feed gets the same
// number as the exchange, although their copy has no owners, dates or executed quantities.
//
// The known hashes below come from a separate Python program that follows these lists.

#include <chrono>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "orderbook/book/order_book.hpp"
#include "orderbook/book/snapshot.hpp"

using namespace std::chrono_literals;
using namespace orderbook::core;
using orderbook::book::ApplyAddResult;
using orderbook::book::BookSnapshot;
using orderbook::book::no_self_match_group;
using orderbook::book::OrderBook;
using orderbook::book::OrderRow;
using orderbook::book::public_state_hash;
using orderbook::book::SelfMatchGroup;
using orderbook::book::state_hash;
using orderbook::book::SubmitResult;
using orderbook::book::TimeInForce;

namespace {

// A row in which every field has its own value.
OrderRow bid_row() {
    return {.id = OrderId{5}, .owner = OwnerId{8}, .time_in_force = TimeInForce::GTD,
            .expire_date = MarketDate{std::chrono::year{2026} / 12 / 31},
            .self_match_group = SelfMatchGroup{3}, .price = Price{18742}, .open_qty = Qty{70},
            .executed_qty = Qty{30}, .arrival_time = Timestamp{11ns}};
}

OrderRow second_bid_row() {
    return {.id = OrderId{6}, .owner = OwnerId{1}, .time_in_force = TimeInForce::GTC,
            .expire_date = no_market_date, .self_match_group = no_self_match_group,
            .price = Price{18740}, .open_qty = Qty{50}, .executed_qty = Qty{0},
            .arrival_time = Timestamp{12ns}};
}

OrderRow ask_row() {
    return {.id = OrderId{7}, .owner = OwnerId{9}, .time_in_force = TimeInForce::GFD,
            .expire_date = no_market_date, .self_match_group = SelfMatchGroup{4},
            .price = Price{18745}, .open_qty = Qty{65}, .executed_qty = Qty{25},
            .arrival_time = Timestamp{13ns}};
}

// Copies of bid_row() that each differ in one field; the date three times, once for each part.
std::vector<std::pair<std::string, OrderRow>> rows_with_one_change() {
    std::vector<std::pair<std::string, OrderRow>> rows;
    const auto changed = [&rows](const std::string& name, auto change) {
        OrderRow row = bid_row();
        change(row);
        rows.emplace_back(name, row);
    };
    changed("id", [](OrderRow& r) { r.id = OrderId{6}; });
    changed("owner", [](OrderRow& r) { r.owner = OwnerId{9}; });
    changed("time_in_force", [](OrderRow& r) { r.time_in_force = TimeInForce::GTC; });
    changed("year", [](OrderRow& r) { r.expire_date = std::chrono::year{2027} / 12 / 31; });
    changed("month", [](OrderRow& r) { r.expire_date = std::chrono::year{2026} / 10 / 31; });
    changed("day", [](OrderRow& r) { r.expire_date = std::chrono::year{2026} / 12 / 30; });
    changed("self_match_group", [](OrderRow& r) { r.self_match_group = SelfMatchGroup{2}; });
    changed("price", [](OrderRow& r) { r.price = Price{18743}; });
    changed("open_qty", [](OrderRow& r) { r.open_qty = Qty{71}; });
    changed("executed_qty", [](OrderRow& r) { r.executed_qty = Qty{31}; });
    changed("arrival_time", [](OrderRow& r) { r.arrival_time = Timestamp{12ns}; });
    return rows;
}

}  // namespace

// ---------- Known hashes ----------

// Nothing rests, but the two sides and the two zero counts still go in.
TEST(StateHashTest, AnEmptyBookGivesTheKnownHash) {
    EXPECT_EQ(state_hash(BookSnapshot{}), 0xbd83fab03a75dd64ULL);
}

TEST(StateHashTest, ABookWithBothSidesGivesTheKnownHash) {
    const BookSnapshot snapshot{.bids = {bid_row(), second_bid_row()}, .asks = {ask_row()}};

    EXPECT_EQ(state_hash(snapshot), 0xad282ea242f0c7abULL);
}

// ---------- What must change the hash ----------

TEST(StateHashTest, EveryFieldOfABidCounts) {
    const auto original = state_hash({.bids = {bid_row()}, .asks = {}});
    for (const auto& [name, row] : rows_with_one_change()) {
        EXPECT_NE(state_hash({.bids = {row}, .asks = {}}), original) << "changed: " << name;
    }
}

TEST(StateHashTest, EveryFieldOfAnAskCounts) {
    const auto original = state_hash({.bids = {}, .asks = {bid_row()}});
    for (const auto& [name, row] : rows_with_one_change()) {
        EXPECT_NE(state_hash({.bids = {}, .asks = {row}}), original) << "changed: " << name;
    }
}

// The side is not in the row, only in which list the row is in.
TEST(StateHashTest, TheSameRowAsABidAndAsAnAskDiffers) {
    EXPECT_NE(state_hash({.bids = {bid_row()}, .asks = {}}),
              state_hash({.bids = {}, .asks = {bid_row()}}));
}

// The same two rows in the same order; only the point where the bids end has moved.
TEST(StateHashTest, WhereTheBidsEndCounts) {
    EXPECT_NE(state_hash({.bids = {bid_row(), second_bid_row()}, .asks = {}}),
              state_hash({.bids = {bid_row()}, .asks = {second_bid_row()}}));
}

// The same orders in another queue order are another book.
TEST(StateHashTest, TheOrderOfTheRowsCounts) {
    EXPECT_NE(state_hash({.bids = {bid_row(), second_bid_row()}, .asks = {}}),
              state_hash({.bids = {second_bid_row(), bid_row()}, .asks = {}}));
}

// ---------- What a public feed shows ----------

TEST(PublicStateHashTest, AnEmptyBookGivesTheKnownHash) {
    EXPECT_EQ(public_state_hash(BookSnapshot{}), 0xbd83fab03a75dd64ULL);
}

TEST(PublicStateHashTest, ABookWithBothSidesGivesTheKnownHash) {
    const BookSnapshot snapshot{.bids = {bid_row(), second_bid_row()}, .asks = {ask_row()}};

    EXPECT_EQ(public_state_hash(snapshot), 0x21a33bf632dbcc4eULL);
}

// The id, price and open quantity change the hash; every other field must leave it alone.
TEST(PublicStateHashTest, OnlyTheFieldsAFeedShowsCount) {
    const std::set<std::string> shown{"id", "price", "open_qty"};
    const auto bid = public_state_hash({.bids = {bid_row()}, .asks = {}});
    const auto ask = public_state_hash({.bids = {}, .asks = {bid_row()}});
    for (const auto& [name, row] : rows_with_one_change()) {
        const bool counts = shown.contains(name);
        EXPECT_EQ(public_state_hash({.bids = {row}, .asks = {}}) != bid, counts) << name;
        EXPECT_EQ(public_state_hash({.bids = {}, .asks = {row}}) != ask, counts) << name;
    }
}

TEST(PublicStateHashTest, TheSideAndTheQueueOrderCount) {
    const auto original = public_state_hash({.bids = {bid_row(), second_bid_row()}, .asks = {}});

    EXPECT_NE(public_state_hash({.bids = {second_bid_row(), bid_row()}, .asks = {}}), original);
    EXPECT_NE(public_state_hash({.bids = {bid_row()}, .asks = {second_bid_row()}}), original);
    EXPECT_NE(public_state_hash({.bids = {}, .asks = {bid_row(), second_bid_row()}}), original);
}

// The exchange's bid asked for 100 and 30 of it traded. A trader who joins after that is told
// only "a bid of 70 rests at 18742", at a later time. Both have the right book: the public hashes
// agree, the full ones cannot.
TEST(PublicStateHashTest, ATraderWhoJoinedLateAgreesWithTheExchange) {
    OrderBook exchange;
    ASSERT_EQ(exchange.submit_order({.id = OrderId{5}, .owner = OwnerId{8}, .side = Side::Buy,
                                     .price = Price{18742}, .total_qty = Qty{100},
                                     .arrival_time = Timestamp{11ns}}),
              SubmitResult::Rested);
    ASSERT_EQ(exchange.submit_order({.id = OrderId{6}, .owner = OwnerId{9}, .side = Side::Sell,
                                     .price = Price{18742}, .total_qty = Qty{30},
                                     .arrival_time = Timestamp{12ns}}),
              SubmitResult::Filled);
    OrderBook trader;
    ASSERT_EQ(trader.apply_add(OrderId{5}, Side::Buy, Price{18742}, Qty{70}, Timestamp{20ns}),
              ApplyAddResult::Accepted);

    EXPECT_EQ(public_state_hash(trader.snapshot()), public_state_hash(exchange.snapshot()));
    EXPECT_NE(state_hash(trader.snapshot()), state_hash(exchange.snapshot()));
}
