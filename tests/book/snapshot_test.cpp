// snapshot: a copy of every order resting in the book.
//
// Every expected result below is worked by hand from these rules:
// - two lists, bids and asks; in each, the best price comes first (bids from the highest price
//   down, asks from the lowest price up), and orders at the same price are oldest first;
// - a row carries every field of the resting order; its side is the list it is in;
// - it is a copy: later changes to the book do not change a snapshot already taken;
// - two snapshots are equal when the same orders rest in the same places, however the two books
//   got there;
// - it only reads: no event, no change.

#include <chrono>
#include <cstddef>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "orderbook/book/order_book.hpp"
#include "orderbook/book/snapshot.hpp"
#include "test_utils.hpp"

using namespace std::chrono_literals;
using namespace orderbook::core;
using orderbook::book::ApplyAddResult;
using orderbook::book::ApplyCancelResult;
using orderbook::book::BookSnapshot;
using orderbook::book::ModifyResult;
using orderbook::book::no_self_match_group;
using orderbook::book::OrderBook;
using orderbook::book::OrderRow;
using orderbook::book::SelfMatchGroup;
using orderbook::book::SubmitResult;
using orderbook::book::TimeInForce;

using ::testing::ElementsAre;
using ::testing::IsEmpty;
using test_utils::other_owner;
using test_utils::set_owner;
using test_utils::test_owner;

namespace {

// The ids of the rows in list order, for the tests that are only about the order of the rows.
std::vector<OrderId> ids(const std::vector<OrderRow>& rows) {
    std::vector<OrderId> result;
    for (const OrderRow& row : rows) result.push_back(row.id);
    return result;
}

}  // namespace

class SnapshotBook : public test_utils::MatchingBook {
protected:
    // Orders arrive in this order, on purpose neither by price nor by id, so only the right walk
    // through the book gives the expected rows.
    // bids 18742: #9, #2   bids 18740: #3   bids 18735: #4
    // asks 18745: #10      asks 18750: #12, #11
    void rest_book() {
        rest(OrderId{4}, Side::Buy, Price{18735}, Qty{40}, Timestamp{1ns});
        rest(OrderId{9}, Side::Buy, Price{18742}, Qty{100}, Timestamp{2ns});
        rest(OrderId{12}, Side::Sell, Price{18750}, Qty{20}, Timestamp{3ns});
        rest(OrderId{3}, Side::Buy, Price{18740}, Qty{50}, Timestamp{4ns});
        rest(OrderId{2}, Side::Buy, Price{18742}, Qty{200}, Timestamp{5ns});
        rest(OrderId{11}, Side::Sell, Price{18750}, Qty{30}, Timestamp{6ns});
        rest(OrderId{10}, Side::Sell, Price{18745}, Qty{75}, Timestamp{7ns});
    }
};

// ---------- Which rows, in which order ----------

TEST_F(SnapshotBook, AnEmptyBookGivesTwoEmptyLists) {
    const BookSnapshot snapshot = book.snapshot();

    EXPECT_THAT(snapshot.bids, IsEmpty());
    EXPECT_THAT(snapshot.asks, IsEmpty());
}

// Highest price first; at 18742, #9 arrived before #2.
TEST_F(SnapshotBook, BidsComeBestPriceFirstThenOldestFirst) {
    rest_book();

    EXPECT_THAT(ids(book.snapshot().bids),
                ElementsAre(OrderId{9}, OrderId{2}, OrderId{3}, OrderId{4}));
}

// Lowest price first; at 18750, #12 arrived before #11.
TEST_F(SnapshotBook, AsksComeBestPriceFirstThenOldestFirst) {
    rest_book();

    EXPECT_THAT(ids(book.snapshot().asks), ElementsAre(OrderId{10}, OrderId{12}, OrderId{11}));
}

// Raising #9's quantity sends it to the back of its level: the list shows the queue as it is
// now, not the order the ids first arrived in.
TEST_F(SnapshotBook, AnOrderThatLostItsPlaceMovesBack) {
    rest_book();
    ASSERT_EQ(book.modify_order({.id = OrderId{9}, .owner = test_owner, .price = Price{18742},
                                 .total_qty = Qty{150}, .arrival_time = Timestamp{8ns}}),
              ModifyResult::LostPriority);

    EXPECT_THAT(ids(book.snapshot().bids),
                ElementsAre(OrderId{2}, OrderId{9}, OrderId{3}, OrderId{4}));
}

// ---------- What a row carries ----------

// Every field has its own value, so a field left out or swapped with another shows.
// The bid asks for 100 and a sell of 30 trades with it: open 70, executed 30.
TEST_F(SnapshotBook, ABidRowCarriesEveryField) {
    const MarketDate last_day{std::chrono::year{2026} / 12 / 31};
    ASSERT_EQ(book.submit_order({.id = OrderId{5}, .owner = OwnerId{8}, .side = Side::Buy,
                                 .price = Price{18742}, .total_qty = Qty{100},
                                 .arrival_time = Timestamp{11ns},
                                 .time_in_force = TimeInForce::GTD, .expire_date = last_day,
                                 .self_match_group = SelfMatchGroup{3}}),
              SubmitResult::Rested);
    ASSERT_EQ(book.submit_order({.id = OrderId{6}, .owner = other_owner, .side = Side::Sell,
                                 .price = Price{18742}, .total_qty = Qty{30},
                                 .arrival_time = Timestamp{12ns}}),
              SubmitResult::Filled);

    const BookSnapshot snapshot = book.snapshot();

    EXPECT_THAT(snapshot.bids, ElementsAre(
        OrderRow{.id = OrderId{5}, .owner = OwnerId{8}, .time_in_force = TimeInForce::GTD,
                 .expire_date = last_day, .self_match_group = SelfMatchGroup{3},
                 .price = Price{18742}, .open_qty = Qty{70}, .executed_qty = Qty{30},
                 .arrival_time = Timestamp{11ns}}
    ));
    EXPECT_THAT(snapshot.asks, IsEmpty());
}

// The same for an ask: it asks for 90 and a buy of 25 trades with it: open 65, executed 25.
TEST_F(SnapshotBook, AnAskRowCarriesEveryField) {
    const MarketDate last_day{std::chrono::year{2027} / 1 / 15};
    ASSERT_EQ(book.submit_order({.id = OrderId{7}, .owner = OwnerId{9}, .side = Side::Sell,
                                 .price = Price{18745}, .total_qty = Qty{90},
                                 .arrival_time = Timestamp{13ns},
                                 .time_in_force = TimeInForce::GTD, .expire_date = last_day,
                                 .self_match_group = SelfMatchGroup{4}}),
              SubmitResult::Rested);
    ASSERT_EQ(book.submit_order({.id = OrderId{8}, .owner = other_owner, .side = Side::Buy,
                                 .price = Price{18745}, .total_qty = Qty{25},
                                 .arrival_time = Timestamp{14ns}}),
              SubmitResult::Filled);

    const BookSnapshot snapshot = book.snapshot();

    EXPECT_THAT(snapshot.asks, ElementsAre(
        OrderRow{.id = OrderId{7}, .owner = OwnerId{9}, .time_in_force = TimeInForce::GTD,
                 .expire_date = last_day, .self_match_group = SelfMatchGroup{4},
                 .price = Price{18745}, .open_qty = Qty{65}, .executed_qty = Qty{25},
                 .arrival_time = Timestamp{13ns}}
    ));
    EXPECT_THAT(snapshot.bids, IsEmpty());
}

// A feed names no owner, validity or group, so the row shows what the book stored instead.
TEST_F(SnapshotBook, AFeedOrderRowHasNoOwnerDateOrGroup) {
    ASSERT_EQ(book.apply_add(OrderId{1}, Side::Buy, Price{18742}, Qty{100}, Timestamp{1ns}),
              ApplyAddResult::Accepted);

    EXPECT_THAT(book.snapshot().bids, ElementsAre(
        OrderRow{.id = OrderId{1}, .owner = no_owner, .time_in_force = TimeInForce::GTC,
                 .expire_date = no_market_date, .self_match_group = no_self_match_group,
                 .price = Price{18742}, .open_qty = Qty{100}, .executed_qty = Qty{0},
                 .arrival_time = Timestamp{1ns}}
    ));
}

// ---------- A copy ----------

// The book is emptied after the snapshot; the snapshot keeps its four bids and three asks.
TEST_F(SnapshotBook, ASnapshotDoesNotFollowTheBook) {
    rest_book();
    const BookSnapshot before = book.snapshot();

    ASSERT_EQ(book.apply_clear(), std::size_t{7});

    EXPECT_EQ(before.bids.size(), std::size_t{4});
    EXPECT_EQ(before.asks.size(), std::size_t{3});
    EXPECT_EQ(book.snapshot(), BookSnapshot{});
}

// ---------- Comparing two books ----------

// The second book also saw #99 come and go, so it sent more events. The same orders rest in the
// same places, so the snapshots are equal: a snapshot shows where a book is, not how it got there.
TEST_F(SnapshotBook, BooksWithDifferentPastsAndTheSameOrdersAreEqual) {
    rest_book();
    test_utils::RecordingListener other_recorder;
    OrderBook other{other_recorder};
    const auto add = [&other](OrderId id, Side side, Price price, Qty qty, Timestamp time) {
        ASSERT_EQ(other.apply_add(id, side, price, qty, time), ApplyAddResult::Accepted);
        set_owner(other, id, test_owner);
    };
    add(OrderId{10}, Side::Sell, Price{18745}, Qty{75}, Timestamp{7ns});
    add(OrderId{99}, Side::Buy, Price{18742}, Qty{10}, Timestamp{1ns});
    add(OrderId{9}, Side::Buy, Price{18742}, Qty{100}, Timestamp{2ns});
    add(OrderId{2}, Side::Buy, Price{18742}, Qty{200}, Timestamp{5ns});
    add(OrderId{3}, Side::Buy, Price{18740}, Qty{50}, Timestamp{4ns});
    add(OrderId{4}, Side::Buy, Price{18735}, Qty{40}, Timestamp{1ns});
    add(OrderId{12}, Side::Sell, Price{18750}, Qty{20}, Timestamp{3ns});
    add(OrderId{11}, Side::Sell, Price{18750}, Qty{30}, Timestamp{6ns});
    ASSERT_EQ(other.apply_cancel(OrderId{99}), ApplyCancelResult::Cancelled);

    EXPECT_EQ(book.snapshot(), other.snapshot());
}

// The same two orders, but #2 was added first in the second book. Price, depth and order count
// agree at every level; only the queue differs, and the snapshot sees it.
TEST_F(SnapshotBook, BooksWithADifferentQueueAreNotEqual) {
    rest(OrderId{1}, Side::Buy, Price{18742}, Qty{100}, Timestamp{1ns});
    rest(OrderId{2}, Side::Buy, Price{18742}, Qty{100}, Timestamp{1ns});
    test_utils::RecordingListener other_recorder;
    OrderBook other{other_recorder};
    for (const OrderId id : {OrderId{2}, OrderId{1}}) {
        ASSERT_EQ(other.apply_add(id, Side::Buy, Price{18742}, Qty{100}, Timestamp{1ns}),
                  ApplyAddResult::Accepted);
        set_owner(other, id, test_owner);
    }

    EXPECT_NE(book.snapshot(), other.snapshot());
}

// ---------- It only reads ----------

// It works on a const book, sends no event, and a second call gives the same rows.
TEST_F(SnapshotBook, ItOnlyReads) {
    rest_book();
    const OrderBook& read_only = book;

    const BookSnapshot first = read_only.snapshot();

    EXPECT_EQ(read_only.snapshot(), first);
    EXPECT_THAT(recorder.events, IsEmpty());
    expect_sound_book();
}
