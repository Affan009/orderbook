#include <chrono>

#include <gtest/gtest.h>

#include "orderbook/book/order.hpp"

using namespace std::chrono_literals;
using namespace orderbook::core;
using orderbook::book::Order;
using orderbook::book::TimeInForce;

TEST(Order, HoldsItsFields) {
    const Timestamp arrival{98765ns};
    const MarketDate expiry{std::chrono::year{2026}, std::chrono::month{12}, std::chrono::day{18}};
    const Order order{.id = OrderId{1}, .side = Side::Buy, .time_in_force = TimeInForce::GTD,
                      .expire_date = expiry, .price = Price{12345}, .open_qty = Qty{100},
                      .executed_qty = Qty{25}, .arrival_time = arrival};
    EXPECT_EQ(order.id, OrderId{1});
    EXPECT_EQ(order.side, Side::Buy);
    EXPECT_EQ(order.time_in_force, TimeInForce::GTD);
    EXPECT_EQ(order.expire_date, expiry);
    EXPECT_EQ(order.price, Price{12345});
    EXPECT_EQ(order.open_qty, Qty{100});
    EXPECT_EQ(order.executed_qty, Qty{25});
    EXPECT_EQ(order.arrival_time, arrival);
}
