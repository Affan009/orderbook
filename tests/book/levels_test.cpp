// top_levels: the best levels of one side, best price first, written into the caller's buffer.
//
// Every expected result below is worked by hand from these rules:
// - one row per price level: its price, its depth (total open quantity) and how many orders rest
//   there;
// - bids from the highest price down, asks from the lowest price up;
// - the buffer's size is how many levels are wanted; the call writes at most that many rows and
//   returns the rows it wrote, as the front part of the caller's buffer (read-only);
// - with fewer levels than the buffer holds, the rows after those are left untouched
//   (padding, as a file format may want, is the caller's job);
// - it only reads: no event, no change;
// - Side::None is a caller's mistake (no order ever rests there): debug builds stop, for
//   top_levels and depth_at alike.

#include <chrono>
#include <cstddef>
#include <span>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "orderbook/book/order_book.hpp"
#include "test_utils.hpp"

using namespace std::chrono_literals;
using namespace orderbook::core;
using orderbook::book::DepthLevel;
using orderbook::book::OrderBook;

using ::testing::ElementsAre;
using ::testing::IsEmpty;
using test_utils::test_owner;

namespace {

// The returned rows as a vector GoogleTest can compare (std::span has no const_iterator in C++20).
std::vector<DepthLevel> as_vector(std::span<const DepthLevel> rows) {
    return {rows.begin(), rows.end()};
}

}  // namespace

class LevelsBook : public test_utils::MatchingBook {
protected:
    // bids 18742: #1 (100), #2 (200)   bids 18740: #3 (50)   bids 18735: #4 (40)
    // asks 18745: #10 (75)             asks 18750: #11 (30), #12 (20)
    void rest_book() {
        rest(OrderId{1}, Side::Buy, Price{18742}, Qty{100}, Timestamp{1ns});
        rest(OrderId{2}, Side::Buy, Price{18742}, Qty{200}, Timestamp{2ns});
        rest(OrderId{3}, Side::Buy, Price{18740}, Qty{50}, Timestamp{3ns});
        rest(OrderId{4}, Side::Buy, Price{18735}, Qty{40}, Timestamp{4ns});
        rest(OrderId{10}, Side::Sell, Price{18745}, Qty{75}, Timestamp{5ns});
        rest(OrderId{11}, Side::Sell, Price{18750}, Qty{30}, Timestamp{6ns});
        rest(OrderId{12}, Side::Sell, Price{18750}, Qty{20}, Timestamp{7ns});
    }

    // A row no real level can produce, to see which rows the call wrote. Buffers start filled
    // with it: Price and Qty have no default value, so a row cannot be left blank.
    static constexpr DepthLevel untouched{.price = Price{-1}, .qty = Qty{0}, .order_count = 99};
};

// ---------- What it writes ----------

// Bids come highest first; 18742 holds two orders (100 + 200).
TEST_F(LevelsBook, BidsComeBestFirstWithDepthAndOrderCount) {
    rest_book();
    std::vector<DepthLevel> rows(5, untouched);

    const std::span<const DepthLevel> written = book.top_levels(Side::Buy, rows);

    EXPECT_THAT(as_vector(written), ElementsAre(
        DepthLevel{.price = Price{18742}, .qty = Qty{300}, .order_count = 2},
        DepthLevel{.price = Price{18740}, .qty = Qty{50}, .order_count = 1},
        DepthLevel{.price = Price{18735}, .qty = Qty{40}, .order_count = 1}
    ));
}

// Asks come lowest first; 18750 holds two orders (30 + 20).
TEST_F(LevelsBook, AsksComeBestFirstWithDepthAndOrderCount) {
    rest_book();
    std::vector<DepthLevel> rows(5, untouched);

    const std::span<const DepthLevel> written = book.top_levels(Side::Sell, rows);

    EXPECT_THAT(as_vector(written), ElementsAre(
        DepthLevel{.price = Price{18745}, .qty = Qty{75}, .order_count = 1},
        DepthLevel{.price = Price{18750}, .qty = Qty{50}, .order_count = 2}
    ));
}

// A buffer of two takes only the best two of the three bid levels.
TEST_F(LevelsBook, ASmallerBufferGetsOnlyTheBestLevels) {
    rest_book();
    std::vector<DepthLevel> rows(2, untouched);

    const std::span<const DepthLevel> written = book.top_levels(Side::Buy, rows);

    EXPECT_THAT(as_vector(written), ElementsAre(
        DepthLevel{.price = Price{18742}, .qty = Qty{300}, .order_count = 2},
        DepthLevel{.price = Price{18740}, .qty = Qty{50}, .order_count = 1}
    ));
}

// The returned rows are the front of the caller's own buffer, not a copy elsewhere.
TEST_F(LevelsBook, TheReturnedRowsAreTheFrontOfTheBuffer) {
    rest_book();
    std::vector<DepthLevel> rows(5, untouched);

    const std::span<const DepthLevel> written = book.top_levels(Side::Sell, rows);

    EXPECT_EQ(written.data(), rows.data());
    EXPECT_EQ(written.size(), std::size_t{2});
}

// Five rows asked, two asks exist: rows 3 to 5 keep what the caller put there.
TEST_F(LevelsBook, RowsAfterTheWrittenOnesAreLeftUntouched) {
    rest_book();
    std::vector<DepthLevel> rows(5, untouched);

    ASSERT_EQ(book.top_levels(Side::Sell, rows).size(), std::size_t{2});

    EXPECT_EQ(rows[2], untouched);
    EXPECT_EQ(rows[3], untouched);
    EXPECT_EQ(rows[4], untouched);
}

// ---------- Nothing to write ----------

TEST_F(LevelsBook, AnEmptySideWritesNothing) {
    rest(OrderId{1}, Side::Buy, Price{18742}, Qty{100}, Timestamp{1ns});
    std::vector<DepthLevel> rows(3, untouched);

    EXPECT_TRUE(book.top_levels(Side::Sell, rows).empty());
    EXPECT_EQ(rows[0], untouched);
}

// An empty buffer asks for no levels: nothing is written, and nothing goes past the buffer.
TEST_F(LevelsBook, AnEmptyBufferWritesNothing) {
    rest_book();

    EXPECT_TRUE(book.top_levels(Side::Buy, std::span<DepthLevel>{}).empty());
}

// ---------- It follows the book ----------

// After a cancel and a partial fill, the rows show the book as it is now.
TEST_F(LevelsBook, RowsFollowCancelsAndFills) {
    rest_book();
    ASSERT_EQ(book.cancel_order({.id = OrderId{1}, .owner = test_owner}),
              orderbook::book::CancelResult::Cancelled);
    // A sell of 60 at 18742 takes 60 of #2's 200.
    ASSERT_EQ(book.submit_order({.id = OrderId{20}, .owner = test_owner, .side = Side::Sell,
                                 .price = Price{18742}, .total_qty = Qty{60},
                                 .arrival_time = Timestamp{8ns}}),
              orderbook::book::SubmitResult::Filled);
    std::vector<DepthLevel> rows(1, untouched);

    const std::span<const DepthLevel> written = book.top_levels(Side::Buy, rows);

    EXPECT_THAT(as_vector(written), ElementsAre(
        DepthLevel{.price = Price{18742}, .qty = Qty{140}, .order_count = 1}));
}

// A query: it works on a const book and sends no event.
TEST_F(LevelsBook, ItOnlyReads) {
    rest_book();
    const OrderBook& read_only = book;
    std::vector<DepthLevel> rows(5, untouched);

    EXPECT_EQ(read_only.top_levels(Side::Buy, rows).size(), std::size_t{3});
    EXPECT_THAT(recorder.events, IsEmpty());
    expect_sound_book();
}

// ---------- A caller's mistake ----------

// No order ever rests on Side::None (the doors refuse it), so asking for it is a bug in the
// caller. The assert's own text names Side::None, which is what these match.
TEST_F(LevelsBook, TopLevelsOfNoSideDies) {
    std::vector<DepthLevel> rows(3, untouched);
    EXPECT_DEBUG_DEATH(static_cast<void>(book.top_levels(Side::None, rows)), "Side::None");
}

TEST_F(LevelsBook, DepthAtNoSideDies) {
    EXPECT_DEBUG_DEATH(static_cast<void>(book.depth_at(Side::None, Price{18742})), "Side::None");
}
