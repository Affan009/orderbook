// EventHasher: a listener that rolls every event a book sends into one number.
//
// What goes into the hash for one event, in this order:
// - which kind of event it is, by its place in BookEvent: OrderAdded 0, OrderReduced 1,
//   OrderRemoved 2, OrderRejected 3, Trade 4, OrderAccepted 5, OrderEnded 6, OrderModified 7,
//   BookCleared 8;
// - its fields in the order the struct lists them; an enum or a bool as its number; the expire
//   date as year, month, day; the arrival time as nanoseconds;
// - an optional price as 1 and the price, or only 0 when there is none;
// - a rejection's reason as which result enum it holds (its place in RejectReason, from 0) and
//   then its number.
//
// The known hashes below come from a separate Python program that follows this list. Every field
// has its own value, so a field left out, repeated or swapped with another shows.

#include <chrono>
#include <optional>

#include <gtest/gtest.h>

#include "orderbook/book/event_hasher.hpp"
#include "orderbook/book/order_book.hpp"

using namespace std::chrono_literals;
using namespace orderbook::book;
using namespace orderbook::core;

// ---------- One event of each kind ----------

TEST(EventHasherTest, NoEventGivesTheStartValue) {
    const EventHasher hasher;

    EXPECT_EQ(hasher.value(), 0xcbf29ce484222325ULL);
}

TEST(EventHasherTest, OrderAddedGivesTheKnownHash) {
    EventHasher hasher;
    hasher.on_added({.seq = SeqNum{21}, .id = OrderId{5}, .side = Side::Sell,
                     .price = Price{18742}, .open_qty = Qty{70}, .last = true});

    EXPECT_EQ(hasher.value(), 0x3a3967c6c84f8dd2ULL);
}

TEST(EventHasherTest, OrderReducedGivesTheKnownHash) {
    EventHasher hasher;
    hasher.on_reduced({.seq = SeqNum{22}, .id = OrderId{6}, .side = Side::Sell,
                       .price = Price{18743}, .open_qty = Qty{60}, .by = Qty{15},
                       .reason = ReduceReason::Filled, .last = true});

    EXPECT_EQ(hasher.value(), 0x8bf9176a7a067b65ULL);
}

TEST(EventHasherTest, OrderRemovedGivesTheKnownHash) {
    EventHasher hasher;
    hasher.on_removed({.seq = SeqNum{23}, .id = OrderId{7}, .side = Side::Sell,
                       .price = Price{18744}, .open_qty = Qty{55},
                       .reason = RemoveReason::Expired, .last = true});

    EXPECT_EQ(hasher.value(), 0x759d69cb11f4be02ULL);
}

TEST(EventHasherTest, OrderRejectedGivesTheKnownHash) {
    EventHasher hasher;
    hasher.on_rejected({.seq = SeqNum{24}, .operation = Operation::Modify, .id = OrderId{8},
                        .reason = ModifyResult::ZeroQuantity, .last = true});

    EXPECT_EQ(hasher.value(), 0xb811ddd676e16a90ULL);
}

TEST(EventHasherTest, TradeGivesTheKnownHash) {
    EventHasher hasher;
    hasher.on_trade({.seq = SeqNum{25}, .trade_id = TradeId{31}, .maker_id = OrderId{9},
                     .taker_id = OrderId{10}, .price = Price{18745}, .qty = Qty{40},
                     .aggressor = Side::Sell, .last = true});

    EXPECT_EQ(hasher.value(), 0x06b7b17142885272ULL);
}

TEST(EventHasherTest, AnAcceptedLimitOrderGivesTheKnownHash) {
    EventHasher hasher;
    hasher.on_accepted({.seq = SeqNum{26}, .id = OrderId{11}, .price = Price{18746},
                        .total_qty = Qty{100}, .arrival_time = Timestamp{1007ns},
                        .side = Side::Sell, .order_type = OrderType::Limit,
                        .time_in_force = TimeInForce::GTD, .last = true,
                        .expire_date = std::chrono::year{2026} / 12 / 31});

    EXPECT_EQ(hasher.value(), 0x4e2337d5f0997cfbULL);
}

TEST(EventHasherTest, AnAcceptedMarketOrderGivesTheKnownHash) {
    EventHasher hasher;
    hasher.on_accepted({.seq = SeqNum{26}, .id = OrderId{11}, .price = std::nullopt,
                        .total_qty = Qty{100}, .arrival_time = Timestamp{1007ns},
                        .side = Side::Sell, .order_type = OrderType::Market,
                        .time_in_force = TimeInForce::IOC, .last = true,
                        .expire_date = no_market_date});

    EXPECT_EQ(hasher.value(), 0x538cff9bff59a0dfULL);
}

TEST(EventHasherTest, OrderEndedGivesTheKnownHash) {
    EventHasher hasher;
    hasher.on_ended({.seq = SeqNum{27}, .id = OrderId{12}, .unfilled_qty = Qty{35},
                     .reason = EndReason::ProtectionLimit, .last = true});

    EXPECT_EQ(hasher.value(), 0x7700d5000b229f35ULL);
}

TEST(EventHasherTest, OrderModifiedGivesTheKnownHash) {
    EventHasher hasher;
    hasher.on_modified({.seq = SeqNum{28}, .id = OrderId{13}, .price = Price{18747},
                        .open_qty = Qty{80}, .arrival_time = Timestamp{1008ns},
                        .side = Side::Sell, .order_type = OrderType::Limit, .last = true});

    EXPECT_EQ(hasher.value(), 0xff7b93d15ec1d53bULL);
}

TEST(EventHasherTest, BookClearedGivesTheKnownHash) {
    EventHasher hasher;
    hasher.on_cleared({.seq = SeqNum{29}, .last = true});

    EXPECT_EQ(hasher.value(), 0xc30492162fba08f1ULL);
}

// ---------- A series of events ----------

// The second event continues from the first one's hash.
TEST(EventHasherTest, EventsRollIntoOneHash) {
    EventHasher hasher;
    hasher.on_added({.seq = SeqNum{21}, .id = OrderId{5}, .side = Side::Sell,
                     .price = Price{18742}, .open_qty = Qty{70}, .last = true});
    hasher.on_trade({.seq = SeqNum{25}, .trade_id = TradeId{31}, .maker_id = OrderId{9},
                     .taker_id = OrderId{10}, .price = Price{18745}, .qty = Qty{40},
                     .aggressor = Side::Sell, .last = true});

    EXPECT_EQ(hasher.value(), 0x413711cf50edfda5ULL);
}

// ---------- Cases that look alike ----------

// 0 is a real price, so "no price" must not hash like it.
TEST(EventHasherTest, NoPriceDiffersFromAPriceOfZero) {
    OrderModified event{.seq = SeqNum{1}, .id = OrderId{1}, .price = std::nullopt,
                        .open_qty = Qty{10}, .arrival_time = Timestamp{1ns}, .side = Side::Buy,
                        .order_type = OrderType::Limit, .last = false};
    EventHasher without_price;
    without_price.on_modified(event);
    event.price = Price{0};
    EventHasher price_of_zero;
    price_of_zero.on_modified(event);

    EXPECT_NE(without_price.value(), price_of_zero.value());
}

// Both reasons are number 1 in their own enum, so the hash must say which enum it is.
TEST(EventHasherTest, TheSameNumberFromAnotherResultEnumDiffers) {
    static_assert(static_cast<int>(CancelResult::UnknownOrderId) ==
                  static_cast<int>(ApplyCancelResult::UnknownOrderId));
    OrderRejected event{.seq = SeqNum{1}, .operation = Operation::Cancel, .id = OrderId{1},
                        .reason = CancelResult::UnknownOrderId, .last = true};
    EventHasher trader_cancel;
    trader_cancel.on_rejected(event);
    event.reason = ApplyCancelResult::UnknownOrderId;
    EventHasher feed_cancel;
    feed_cancel.on_rejected(event);

    EXPECT_NE(trader_cancel.value(), feed_cancel.value());
}

// ---------- Listening to a real book ----------

// Both books get a bid for 100 and end empty: one bid is cancelled, the other trades. The state
// hashes agree, and the event hashes tell the two pasts apart.
TEST(EventHasherTest, TwoWaysToTheSameStateDiffer) {
    const OrderRequest bid{.id = OrderId{1}, .owner = OwnerId{1}, .side = Side::Buy,
                           .price = Price{18742}, .total_qty = Qty{100},
                           .arrival_time = Timestamp{1ns}};
    EventHasher cancelled_hasher;
    OrderBook cancelled{cancelled_hasher};
    ASSERT_EQ(cancelled.submit_order(bid), SubmitResult::Rested);
    ASSERT_EQ(cancelled.cancel_order({.id = OrderId{1}, .owner = OwnerId{1}}),
              CancelResult::Cancelled);
    EventHasher traded_hasher;
    OrderBook traded{traded_hasher};
    ASSERT_EQ(traded.submit_order(bid), SubmitResult::Rested);
    ASSERT_EQ(traded.submit_order({.id = OrderId{2}, .owner = OwnerId{2}, .side = Side::Sell,
                                   .price = Price{18742}, .total_qty = Qty{100},
                                   .arrival_time = Timestamp{2ns}}),
              SubmitResult::Filled);

    EXPECT_EQ(state_hash(cancelled.snapshot()), state_hash(traded.snapshot()));
    EXPECT_NE(cancelled_hasher.value(), traded_hasher.value());
}

// The same requests give the same events, so the same hash, on every run.
TEST(EventHasherTest, TheSameRequestsGiveTheSameHash) {
    const auto run = [] {
        EventHasher hasher;
        OrderBook book{hasher};
        EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = OwnerId{1}, .side = Side::Buy,
                                     .price = Price{18742}, .total_qty = Qty{100},
                                     .arrival_time = Timestamp{1ns}}),
                  SubmitResult::Rested);
        EXPECT_EQ(book.submit_order({.id = OrderId{2}, .owner = OwnerId{2}, .side = Side::Sell,
                                     .price = Price{18742}, .total_qty = Qty{30},
                                     .arrival_time = Timestamp{2ns}}),
                  SubmitResult::Filled);
        EXPECT_EQ(book.cancel_order({.id = OrderId{9}, .owner = OwnerId{1}}),
                  CancelResult::UnknownOrderId);
        return hasher.value();
    };

    EXPECT_EQ(run(), run());
}
