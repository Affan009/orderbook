// apply_clear: a feed says "start again" (a snapshot follows, the venue reset, or a new day of a
// replay), so the book drops everything it holds (decision 0028).
//
// Every expected result below is worked by hand from these rules:
// - every resting order and every level goes; the call returns how many orders it removed;
// - it sends exactly one event, BookCleared, with last = true, even when the book was empty;
//   there is no OrderRemoved per order;
// - the sequence number and the trade id counter keep running: the clear is just the next event;
// - the book's settings (the protection band) stay;
// - after a clear, the book is an ordinary empty book: ids can be used again and a snapshot's
//   orders can be added back.

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <utility>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "orderbook/book/order_book.hpp"
#include "test_utils.hpp"

using namespace std::chrono_literals;
using namespace orderbook::core;
using orderbook::book::ApplyAddResult;
using orderbook::book::BookCleared;
using orderbook::book::NullListener;
using orderbook::book::OrderAdded;
using orderbook::book::OrderBook;
using orderbook::book::OrderBookListener;
using orderbook::book::OrderRemoved;
using orderbook::book::OrderType;
using orderbook::book::SubmitResult;
using orderbook::book::TimeInForce;
using orderbook::book::Trade;

using ::testing::ElementsAre;
using test_utils::test_owner;

class ClearBook : public test_utils::MatchingBook {
protected:
    // Two bids and two asks from the feed (seq 1-4), and one GFD bid from a trader (seq 5, 6).
    void rest_five_orders() {
        rest(OrderId{1}, Side::Buy, Price{18742}, Qty{100}, Timestamp{1ns});
        rest(OrderId{2}, Side::Buy, Price{18740}, Qty{50}, Timestamp{2ns});
        rest(OrderId{10}, Side::Sell, Price{18745}, Qty{75}, Timestamp{3ns});
        rest(OrderId{11}, Side::Sell, Price{18750}, Qty{30}, Timestamp{4ns});
        ASSERT_EQ(book.submit_order({.id = OrderId{3}, .owner = test_owner, .side = Side::Buy,
                                     .price = Price{18742}, .total_qty = Qty{20},
                                     .arrival_time = Timestamp{5ns},
                                     .time_in_force = TimeInForce::GFD}),
                  SubmitResult::Rested);
        recorder.events.clear();
    }
};

// ---------- What a clear removes and sends ----------

// Five orders on four levels: all go, one event says so, and the count is 5.
TEST_F(ClearBook, RemovesEveryOrderAndLevelWithOneEvent) {
    rest_five_orders();

    EXPECT_EQ(book.apply_clear(), std::size_t{5});

    EXPECT_THAT(recorder.events, ElementsAre(BookCleared{.seq = SeqNum{7}, .last = true}));
    EXPECT_FALSE(book.best_bid().has_value());
    EXPECT_FALSE(book.best_ask().has_value());
    EXPECT_EQ(book.depth_at(Side::Buy, Price{18742}), Qty{0});
    EXPECT_EQ(book.depth_at(Side::Sell, Price{18745}), Qty{0});
    EXPECT_FALSE(book.find_order(OrderId{1}).has_value());
    EXPECT_FALSE(book.find_order(OrderId{3}).has_value());
    EXPECT_FALSE(book.find_order(OrderId{11}).has_value());
    expect_sound_book();
}

// An empty book still reports the reset: a listener learns the book is back to a known state.
TEST_F(ClearBook, AnEmptyBookStillSendsBookCleared) {
    EXPECT_EQ(book.apply_clear(), std::size_t{0});

    EXPECT_THAT(recorder.events, ElementsAre(BookCleared{.seq = SeqNum{1}, .last = true}));
    expect_sound_book();
}

// Two clears in a row: the second removes nothing but is still reported, with the next seq.
TEST_F(ClearBook, ASecondClearIsReportedToo) {
    rest_five_orders();
    ASSERT_EQ(book.apply_clear(), std::size_t{5});

    EXPECT_EQ(book.apply_clear(), std::size_t{0});

    EXPECT_THAT(recorder.events, ElementsAre(BookCleared{.seq = SeqNum{7}, .last = true},
                                             BookCleared{.seq = SeqNum{8}, .last = true}));
}

// ---------- What keeps running ----------

// The sequence number does not restart: the first add after the clear is the next number.
TEST_F(ClearBook, TheSequenceNumberKeepsRunning) {
    rest_five_orders();
    ASSERT_EQ(book.apply_clear(), std::size_t{5});
    recorder.events.clear();

    ASSERT_EQ(book.apply_add(OrderId{1}, Side::Buy, Price{18742}, Qty{100}, Timestamp{8ns}),
              ApplyAddResult::Accepted);

    EXPECT_THAT(recorder.events, ElementsAre(
        OrderAdded{.seq = SeqNum{8}, .id = OrderId{1}, .side = Side::Buy, .price = Price{18742},
                   .open_qty = Qty{100}, .last = true}
    ));
}

// The book's own trade ids do not restart: the first trade after a clear is trade 2, not 1.
TEST_F(ClearBook, TradeIdsKeepRunning) {
    rest(OrderId{10}, Side::Sell, Price{18745}, Qty{50}, Timestamp{1ns});
    ASSERT_EQ(book.submit_order({.id = OrderId{1}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{18745}, .total_qty = Qty{10},
                                 .arrival_time = Timestamp{2ns}}),
              SubmitResult::Filled);
    ASSERT_EQ(book.apply_clear(), std::size_t{1});
    rest(OrderId{20}, Side::Sell, Price{18745}, Qty{50}, Timestamp{3ns});

    ASSERT_EQ(book.submit_order({.id = OrderId{2}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{18745}, .total_qty = Qty{10},
                                 .arrival_time = Timestamp{4ns}}),
              SubmitResult::Filled);

    ASSERT_GE(recorder.events.size(), 2U);
    EXPECT_THAT(recorder.events[1], ::testing::VariantWith<Trade>(::testing::Field(
                                        &Trade::trade_id, TradeId{2})));
}

// The protection band stays: a market buy after the clear still stops 10 ticks above the best ask.
TEST(ClearSettings, TheProtectionBandStays) {
    test_utils::RecordingListener recorder;
    OrderBook book{recorder, {.protection_band = PriceDelta{10}}};
    ASSERT_EQ(book.apply_add(OrderId{1}, Side::Sell, Price{18745}, Qty{60}, Timestamp{1ns}),
              ApplyAddResult::Accepted);
    ASSERT_EQ(book.apply_clear(), std::size_t{1});
    ASSERT_EQ(book.apply_add(OrderId{10}, Side::Sell, Price{18745}, Qty{60}, Timestamp{2ns}),
              ApplyAddResult::Accepted);
    ASSERT_EQ(book.apply_add(OrderId{11}, Side::Sell, Price{18760}, Qty{50}, Timestamp{3ns}),
              ApplyAddResult::Accepted);

    // The limit is 18745 + 10 = 18755: the 60 trade, the 50 at 18760 are beyond it.
    EXPECT_EQ(book.submit_order({.id = OrderId{2}, .owner = test_owner, .side = Side::Buy,
                                 .order_type = OrderType::Market, .price = std::nullopt,
                                 .total_qty = Qty{100}, .arrival_time = Timestamp{4ns}}),
              SubmitResult::Cancelled);
    EXPECT_EQ(book.depth_at(Side::Sell, Price{18760}), Qty{50});
}

// ---------- After a clear ----------

// A snapshot follows a clear: the same ids come back (they are not duplicates any more), and the
// rebuilt book is sound.
TEST_F(ClearBook, ASnapshotCanRebuildTheBookWithTheSameIds) {
    rest_five_orders();
    ASSERT_EQ(book.apply_clear(), std::size_t{5});

    EXPECT_EQ(book.apply_add(OrderId{1}, Side::Buy, Price{18741}, Qty{40}, Timestamp{8ns}),
              ApplyAddResult::Accepted);
    EXPECT_EQ(book.apply_add(OrderId{10}, Side::Sell, Price{18746}, Qty{25}, Timestamp{9ns}),
              ApplyAddResult::Accepted);

    EXPECT_EQ(book.best_bid(), Price{18741});
    EXPECT_EQ(book.best_ask(), Price{18746});
    EXPECT_EQ(book.depth_at(Side::Buy, Price{18742}), Qty{0});
    expect_sound_book();
}

// Nothing is left for end-of-day expiry: the GFD bid went with the clear.
TEST_F(ClearBook, NothingIsLeftToExpire) {
    rest_five_orders();
    ASSERT_EQ(book.apply_clear(), std::size_t{5});
    recorder.events.clear();

    EXPECT_EQ(book.expire_orders(MarketDate{std::chrono::year{2026}, std::chrono::month{12},
                                            std::chrono::day{15}}),
              std::size_t{0});
    EXPECT_TRUE(recorder.events.empty());
}

// ---------- Listeners ----------

namespace {
// Rebuilds depth per (side, price) from events alone, and empties itself on BookCleared.
class DepthMirror final : public OrderBookListener {
public:
    void on_added(const OrderAdded& e) noexcept override {
        depth[{e.side, e.price}] += e.open_qty.value();
    }
    void on_removed(const OrderRemoved& e) noexcept override {
        depth[{e.side, e.price}] -= e.open_qty.value();
        if (depth[{e.side, e.price}] == 0) depth.erase({e.side, e.price});
    }
    void on_cleared(const BookCleared&) noexcept override { depth.clear(); }

    std::map<std::pair<Side, Price>, std::int64_t> depth;
};
} // namespace

// A listener that only watches events stays in step with the book across a clear and a rebuild.
TEST(ClearListeners, AMirrorBuiltFromEventsMatchesTheBookAfterAClear) {
    DepthMirror mirror;
    OrderBook book{mirror};
    ASSERT_EQ(book.apply_add(OrderId{1}, Side::Buy, Price{18742}, Qty{100}, Timestamp{1ns}),
              ApplyAddResult::Accepted);
    ASSERT_EQ(book.apply_add(OrderId{2}, Side::Sell, Price{18745}, Qty{75}, Timestamp{2ns}),
              ApplyAddResult::Accepted);
    ASSERT_EQ(book.apply_clear(), std::size_t{2});
    ASSERT_EQ(book.apply_add(OrderId{3}, Side::Buy, Price{18740}, Qty{30}, Timestamp{3ns}),
              ApplyAddResult::Accepted);

    const std::map<std::pair<Side, Price>, std::int64_t> expected{
        {{Side::Buy, Price{18740}}, 30}};
    EXPECT_EQ(mirror.depth, expected);
    EXPECT_EQ(book.depth_at(Side::Buy, Price{18740}), Qty{30});
}

// The default listener accepts BookCleared and does nothing.
TEST(ClearListeners, TheDefaultListenerIgnoresIt) {
    NullListener listener;
    listener.on_cleared(BookCleared{.seq = SeqNum{1}, .last = true});
    SUCCEED();
}
