#include <chrono>

#include <gtest/gtest.h>

#include "orderbook/book/order_book.hpp"

using namespace std::chrono_literals;
using namespace orderbook::core;
using orderbook::book::ApplyAddResult;
using orderbook::book::InvariantViolation;
using orderbook::book::OrderBook;
using orderbook::book::SubmitResult;
using orderbook::book::TimeInForce;

// ---------- Test-only access to the book's private storage ----------
// OrderBook declares `friend struct OrderBookTestAccess;`. Only these tests use it, to break
// the book on purpose and prove the checker notices. Production code never touches it.
namespace orderbook::book {
struct OrderBookTestAccess {
    static auto& bids(OrderBook& book) { return book.bids_; }
    static auto& asks(OrderBook& book) { return book.asks_; }
    static auto& orders_by_id(OrderBook& book) { return book.orders_by_id_; }
};
} // namespace orderbook::book

using orderbook::book::OrderBookTestAccess;

namespace {

// Passes when the checker finds nothing wrong; on failure, prints which invariant broke.
void expect_healthy(const OrderBook& book) {
    const auto violation = book.check_invariants();
    EXPECT_FALSE(violation.has_value())
        << "check_invariants() reported violation #" << static_cast<int>(*violation);
}

} // namespace

// ---------- Shared starting book ----------
// Bids at 18742, front to back: #1 (100), #2 (200). Bid #3 (50) alone at 18740.
// Ask #10 (75) alone at 18745. Four orders, three levels, depth at 18742 is 300.
class InvariantBook : public ::testing::Test {
protected:
    void SetUp() override {
        ASSERT_EQ(book.apply_add(OrderId{1}, Side::Buy, Price{18742}, Qty{100}, Timestamp{1ns}),
                  ApplyAddResult::Accepted);
        ASSERT_EQ(book.apply_add(OrderId{2}, Side::Buy, Price{18742}, Qty{200}, Timestamp{2ns}),
                  ApplyAddResult::Accepted);
        ASSERT_EQ(book.apply_add(OrderId{3}, Side::Buy, Price{18740}, Qty{50}, Timestamp{3ns}),
                  ApplyAddResult::Accepted);
        ASSERT_EQ(book.apply_add(OrderId{10}, Side::Sell, Price{18745}, Qty{75}, Timestamp{4ns}),
                  ApplyAddResult::Accepted);
    }

    OrderBook book;
};

// ---------- A healthy book stays healthy through every public operation ----------

TEST(Invariants, EmptyBookIsHealthy) {
    const OrderBook book;
    expect_healthy(book);
}

TEST_F(InvariantBook, HealthyAfterApplyAdds) { expect_healthy(book); }

TEST_F(InvariantBook, HealthyAfterApplyCancelOfFrontOfQueue) {
    ASSERT_EQ(book.apply_cancel(OrderId{1}), orderbook::book::ApplyCancelResult::Cancelled);
    expect_healthy(book);
}

TEST_F(InvariantBook, HealthyAfterApplyCancelOfLastOrderAtLevel) {
    ASSERT_EQ(book.apply_cancel(OrderId{3}), orderbook::book::ApplyCancelResult::Cancelled);
    expect_healthy(book);
}

TEST_F(InvariantBook, HealthyAfterApplyModifyKeepingPlace) {
    ASSERT_EQ(book.apply_modify(OrderId{1}, Price{18742}, Qty{60}, Timestamp{5ns}),
              orderbook::book::ApplyModifyResult::Modified);
    expect_healthy(book);
}

TEST_F(InvariantBook, HealthyAfterApplyModifyIncreasingQty) {
    ASSERT_EQ(book.apply_modify(OrderId{1}, Price{18742}, Qty{150}, Timestamp{5ns}),
              orderbook::book::ApplyModifyResult::Modified);
    expect_healthy(book);
}

TEST_F(InvariantBook, HealthyAfterApplyModifyMovingOnlyOrderToNewPrice) {
    ASSERT_EQ(book.apply_modify(OrderId{3}, Price{18741}, Qty{50}, Timestamp{5ns}),
              orderbook::book::ApplyModifyResult::Modified);
    expect_healthy(book);
}

TEST_F(InvariantBook, HealthyAfterApplyReduce) {
    ASSERT_EQ(book.apply_reduce(OrderId{2}, Qty{50}), orderbook::book::ApplyReduceResult::Reduced);
    expect_healthy(book);
}

TEST_F(InvariantBook, HealthyAfterApplyReduceRemovingOrder) {
    ASSERT_EQ(book.apply_reduce(OrderId{3}, Qty{50}), orderbook::book::ApplyReduceResult::Removed);
    expect_healthy(book);
}

TEST_F(InvariantBook, HealthyAfterApplyReplace) {
    ASSERT_EQ(book.apply_replace(OrderId{1}, OrderId{20}, Price{18743}, Qty{100}, Timestamp{5ns}),
              orderbook::book::ApplyReplaceResult::Replaced);
    expect_healthy(book);
}

TEST_F(InvariantBook, HealthyAfterRejectedOperations) {
    ASSERT_EQ(book.apply_add(OrderId{1}, Side::Sell, Price{18750}, Qty{10}, Timestamp{5ns}),
              ApplyAddResult::DuplicateOrderId);
    ASSERT_EQ(book.apply_cancel(OrderId{99}), orderbook::book::ApplyCancelResult::UnknownOrderId);
    ASSERT_EQ(book.apply_modify(OrderId{1}, Price{18742}, Qty{0}, Timestamp{6ns}),
              orderbook::book::ApplyModifyResult::ZeroQuantity);
    expect_healthy(book);
}

// Queries must never create levels (the `bids_[price]` trap from print_book).
TEST_F(InvariantBook, HealthyAfterQueriesOnMissingPrices) {
    EXPECT_EQ(book.depth_at(Side::Buy, Price{18700}), Qty{0});
    EXPECT_EQ(book.depth_at(Side::Sell, Price{18800}), Qty{0});
    EXPECT_FALSE(book.find_order(OrderId{99}).has_value());
    EXPECT_FALSE(book.queue_ahead(OrderId{99}).has_value());
    expect_healthy(book);
}

// ---------- The checker notices each kind of damage ----------
// Each test breaks the book through OrderBookTestAccess and expects one specific report.
// Precedence the checker follows, when one corruption breaks two things:
//   an order's own checks (qty, side, price, time in force, expire date, index entry) come before
//   its level's depth check,
//   and the walk over all orders comes before the final count comparison.

TEST_F(InvariantBook, ReportsOrderWithZeroQty) {
    OrderBookTestAccess::orders_by_id(book).at(OrderId{1})->open_qty = Qty{0};
    EXPECT_EQ(book.check_invariants(), InvariantViolation::NonPositiveQty);
}

TEST_F(InvariantBook, ReportsSellOrderInBids) {
    OrderBookTestAccess::orders_by_id(book).at(OrderId{3})->side = Side::Sell;
    EXPECT_EQ(book.check_invariants(), InvariantViolation::WrongSide);
}

TEST_F(InvariantBook, ReportsBuyOrderInAsks) {
    OrderBookTestAccess::orders_by_id(book).at(OrderId{10})->side = Side::Buy;
    EXPECT_EQ(book.check_invariants(), InvariantViolation::WrongSide);
}

TEST_F(InvariantBook, ReportsOrderWhosePriceDiffersFromItsLevel) {
    OrderBookTestAccess::orders_by_id(book).at(OrderId{2})->price = Price{18741};
    EXPECT_EQ(book.check_invariants(), InvariantViolation::WrongPrice);
}

// ---------- Validity (decision 0027) ----------
// A resting order is never IOC or FOK (they never rest), and it has an expire date exactly when
// it is GTD.

namespace {

constexpr MarketDate december_18{std::chrono::year{2026}, std::chrono::month{12},
                                 std::chrono::day{18}};

}  // namespace

// GTC (#1-#3 and #10, from the feed), GFD and GTD all rest healthily side by side.
TEST_F(InvariantBook, HealthyWithEveryTimeInForceThatRests) {
    ASSERT_EQ(book.submit_order({.id = OrderId{20}, .side = Side::Buy, .price = Price{18730},
                                 .total_qty = Qty{10}, .arrival_time = Timestamp{5ns},
                                 .time_in_force = TimeInForce::GFD}),
              SubmitResult::Rested);
    ASSERT_EQ(book.submit_order({.id = OrderId{21}, .side = Side::Sell, .price = Price{18750},
                                 .total_qty = Qty{10}, .arrival_time = Timestamp{6ns},
                                 .time_in_force = TimeInForce::GTD,
                                 .expire_date = december_18}),
              SubmitResult::Rested);
    expect_healthy(book);
}

TEST_F(InvariantBook, ReportsIocOrderRestingInBids) {
    OrderBookTestAccess::orders_by_id(book).at(OrderId{1})->time_in_force = TimeInForce::IOC;
    EXPECT_EQ(book.check_invariants(), InvariantViolation::WrongTimeInForce);
}

TEST_F(InvariantBook, ReportsFokOrderRestingInAsks) {
    OrderBookTestAccess::orders_by_id(book).at(OrderId{10})->time_in_force = TimeInForce::FOK;
    EXPECT_EQ(book.check_invariants(), InvariantViolation::WrongTimeInForce);
}

// A GTD bid that has lost its date.
TEST_F(InvariantBook, ReportsGtdOrderWithoutADate) {
    ASSERT_EQ(book.submit_order({.id = OrderId{20}, .side = Side::Buy, .price = Price{18730},
                                 .total_qty = Qty{10}, .arrival_time = Timestamp{5ns},
                                 .time_in_force = TimeInForce::GTD,
                                 .expire_date = december_18}),
              SubmitResult::Rested);
    OrderBookTestAccess::orders_by_id(book).at(OrderId{20})->expire_date = no_market_date;
    EXPECT_EQ(book.check_invariants(), InvariantViolation::WrongExpireDate);
}

// A GTC ask (from the feed) that has gained a date.
TEST_F(InvariantBook, ReportsGtcOrderWithADate) {
    OrderBookTestAccess::orders_by_id(book).at(OrderId{10})->expire_date = december_18;
    EXPECT_EQ(book.check_invariants(), InvariantViolation::WrongExpireDate);
}

// A GFD bid that has gained a date.
TEST_F(InvariantBook, ReportsGfdOrderWithADate) {
    ASSERT_EQ(book.submit_order({.id = OrderId{20}, .side = Side::Buy, .price = Price{18730},
                                 .total_qty = Qty{10}, .arrival_time = Timestamp{5ns},
                                 .time_in_force = TimeInForce::GFD}),
              SubmitResult::Rested);
    OrderBookTestAccess::orders_by_id(book).at(OrderId{20})->expire_date = december_18;
    EXPECT_EQ(book.check_invariants(), InvariantViolation::WrongExpireDate);
}

TEST_F(InvariantBook, ReportsEmptyLevel) {
    OrderBookTestAccess::bids(book)[Price{18700}];  // operator[] creates an empty level
    EXPECT_EQ(book.check_invariants(), InvariantViolation::EmptyLevel);
}

TEST_F(InvariantBook, ReportsEmptyAskLevel) {
    OrderBookTestAccess::asks(book)[Price{18800}];
    EXPECT_EQ(book.check_invariants(), InvariantViolation::EmptyLevel);
}

// Only depth breaks: #3 is alone at 18740; stored depth stays 50, orders now sum to 100.
// Qty, side, price, index and count are all unchanged.
TEST_F(InvariantBook, ReportsDepthThatDisagreesWithOrders) {
    OrderBookTestAccess::orders_by_id(book).at(OrderId{3})->open_qty = Qty{100};
    EXPECT_EQ(book.check_invariants(), InvariantViolation::DepthMismatch);
}

// A negative quantity can only exist where the assert in Qty is compiled out (release).
#ifdef NDEBUG
TEST_F(InvariantBook, ReportsBidWithNegativeQty) {
    OrderBookTestAccess::orders_by_id(book).at(OrderId{3})->open_qty = Qty{-5};
    EXPECT_EQ(book.check_invariants(), InvariantViolation::NonPositiveQty);
}

TEST_F(InvariantBook, ReportsAskWithNegativeQty) {
    OrderBookTestAccess::orders_by_id(book).at(OrderId{10})->open_qty = Qty{-5};
    EXPECT_EQ(book.check_invariants(), InvariantViolation::NonPositiveQty);
}
#endif

// The checker walks the two sides in two separate loops, so each rule is also broken on the asks.
TEST_F(InvariantBook, ReportsAskWithZeroQty) {
    OrderBookTestAccess::orders_by_id(book).at(OrderId{10})->open_qty = Qty{0};
    EXPECT_EQ(book.check_invariants(), InvariantViolation::NonPositiveQty);
}

TEST_F(InvariantBook, ReportsAskWhosePriceDiffersFromItsLevel) {
    OrderBookTestAccess::orders_by_id(book).at(OrderId{10})->price = Price{18746};
    EXPECT_EQ(book.check_invariants(), InvariantViolation::WrongPrice);
}

TEST_F(InvariantBook, ReportsAskDepthThatDisagreesWithOrders) {
    OrderBookTestAccess::orders_by_id(book).at(OrderId{10})->open_qty = Qty{100};
    EXPECT_EQ(book.check_invariants(), InvariantViolation::DepthMismatch);
}

TEST_F(InvariantBook, ReportsQueuedAskMissingFromIndex) {
    OrderBookTestAccess::orders_by_id(book).erase(OrderId{10});
    EXPECT_EQ(book.check_invariants(), InvariantViolation::IndexMismatch);
}

// Here the id is in the index but leads to another order.
TEST_F(InvariantBook, ReportsAskWhoseIndexEntryPointsAtAnotherOrder) {
    auto& index = OrderBookTestAccess::orders_by_id(book);
    index.at(OrderId{10}) = index.at(OrderId{2});
    EXPECT_EQ(book.check_invariants(), InvariantViolation::IndexMismatch);
}

TEST_F(InvariantBook, ReportsQueuedOrderMissingFromIndex) {
    OrderBookTestAccess::orders_by_id(book).erase(OrderId{3});
    EXPECT_EQ(book.check_invariants(), InvariantViolation::IndexMismatch);
}

TEST_F(InvariantBook, ReportsIndexEntriesPointingAtTheWrongOrders) {
    auto& index = OrderBookTestAccess::orders_by_id(book);
    std::swap(index.at(OrderId{1}), index.at(OrderId{2}));  // both ids exist, both point wrong
    EXPECT_EQ(book.check_invariants(), InvariantViolation::IndexMismatch);
}

// Only the count breaks: #4 is a new index entry pointing at #2's order, with no order of
// its own. Every queued order still finds itself in the walk, so only the final count
// (4 queued vs 5 entries) catches it.
TEST_F(InvariantBook, ReportsIndexEntryWithNoQueuedOrder) {
    auto& index = OrderBookTestAccess::orders_by_id(book);
    index.emplace(OrderId{4}, index.at(OrderId{2}));
    EXPECT_EQ(book.check_invariants(), InvariantViolation::CountMismatch);
}
