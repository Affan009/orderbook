// The largest quantity of one order, max_order_qty. The book adds up the open quantities of a price
// level in 64 bits; with no limit, two huge orders at one price could pass the end of that number.
//
// Five calls bring a new quantity into the book: submit_order, modify_order, apply_add,
// apply_modify and apply_replace. Each takes the limit itself, and refuses one more than it with
// QuantityTooLarge, right after the check for a zero quantity. apply_reduce and apply_execute only
// take quantity away, so they have no such check.

#include <chrono>
#include <optional>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "orderbook/book/order_book.hpp"
#include "test_utils.hpp"

using namespace std::chrono_literals;
using namespace orderbook::book;
using namespace orderbook::core;
using test_utils::other_owner;
using test_utils::test_owner;
using ::testing::ElementsAre;

namespace {
constexpr Qty one_too_many = max_order_qty + Qty{1};

class QuantityLimitBook : public test_utils::MatchingBook {
protected:
    // The last call sent one event, the refusal, and left the book as it was `before`.
    void expect_only_refused(Operation operation, OrderId id, RejectReason reason,
                             const BookSnapshot& before) {
        EXPECT_THAT(recorder.events, ElementsAre(
            OrderRejected{.seq = SeqNum{3}, .operation = operation, .id = id, .reason = reason,
                          .last = true}
        ));
        EXPECT_EQ(book.snapshot(), before);
        expect_sound_book();
    }

    // A bid and an ask, which take the sequence numbers 1 and 2.
    void SetUp() override {
        rest(OrderId{1}, Side::Buy, Price{18740}, Qty{100}, Timestamp{1ns});
        rest(OrderId{2}, Side::Sell, Price{18745}, Qty{75}, Timestamp{2ns});
    }
};
} // namespace

// ---------- The limit itself is accepted ----------

TEST_F(QuantityLimitBook, EveryCallTakesTheLargestQuantity) {
    EXPECT_EQ(book.submit_order({.id = OrderId{3}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{18741}, .total_qty = max_order_qty,
                                 .arrival_time = Timestamp{3ns}}),
              SubmitResult::Rested);
    EXPECT_EQ(book.modify_order({.id = OrderId{1}, .owner = test_owner, .price = Price{18741},
                                 .total_qty = max_order_qty, .arrival_time = Timestamp{4ns}}),
              ModifyResult::LostPriority);
    EXPECT_EQ(book.apply_add(OrderId{4}, Side::Buy, Price{18741}, max_order_qty, Timestamp{5ns}),
              ApplyAddResult::Accepted);
    EXPECT_EQ(book.apply_modify(OrderId{2}, Price{18745}, max_order_qty, Timestamp{6ns}),
              ApplyModifyResult::Modified);
    EXPECT_EQ(book.apply_replace(OrderId{2}, OrderId{5}, Price{18746}, max_order_qty,
                                 Timestamp{7ns}),
              ApplyReplaceResult::Replaced);

    // The level's total is exact: three orders of 1,000,000,000,000.
    EXPECT_EQ(book.depth_at(Side::Buy, Price{18741}), Qty{3'000'000'000'000});
    EXPECT_EQ(book.depth_at(Side::Sell, Price{18746}), max_order_qty);
    expect_sound_book();
}

// ---------- One more is refused, and changes nothing ----------

// The buy would trade with the ask: it is refused before that.
TEST_F(QuantityLimitBook, SubmitIsRefusedBeforeAnyTrade) {
    const BookSnapshot before = book.snapshot();
    EXPECT_EQ(book.submit_order({.id = OrderId{3}, .owner = test_owner, .side = Side::Buy,
                                 .price = Price{18745}, .total_qty = one_too_many,
                                 .arrival_time = Timestamp{3ns}}),
              SubmitResult::QuantityTooLarge);
    expect_only_refused(Operation::Submit, OrderId{3}, SubmitResult::QuantityTooLarge, before);
}

// A market order never rests, so it could not break a level's total; the limit holds for it too.
TEST_F(QuantityLimitBook, AMarketOrderIsRefusedToo) {
    const BookSnapshot before = book.snapshot();
    EXPECT_EQ(book.submit_order({.id = OrderId{3}, .owner = test_owner, .side = Side::Buy,
                                 .order_type = OrderType::Market, .price = std::nullopt,
                                 .total_qty = one_too_many, .arrival_time = Timestamp{3ns}}),
              SubmitResult::QuantityTooLarge);
    expect_only_refused(Operation::Submit, OrderId{3}, SubmitResult::QuantityTooLarge, before);
}

TEST_F(QuantityLimitBook, ModifyIsRefusedAndTheOrderStaysAsItWas) {
    const BookSnapshot before = book.snapshot();
    EXPECT_EQ(book.modify_order({.id = OrderId{1}, .owner = test_owner, .price = Price{18741},
                                 .total_qty = one_too_many, .arrival_time = Timestamp{3ns}}),
              ModifyResult::QuantityTooLarge);
    expect_only_refused(Operation::Modify, OrderId{1}, ModifyResult::QuantityTooLarge, before);
}

// The limit is on the total the trader asks for. #1 has traded 40, so one more than the limit
// would leave less than the limit open; it is refused all the same.
TEST_F(QuantityLimitBook, ModifyCountsWhatHasAlreadyTraded) {
    ASSERT_EQ(book.submit_order({.id = OrderId{3}, .owner = test_owner, .side = Side::Sell,
                                 .price = Price{18740}, .total_qty = Qty{40},
                                 .arrival_time = Timestamp{3ns}}),
              SubmitResult::Filled);

    EXPECT_EQ(book.modify_order({.id = OrderId{1}, .owner = test_owner, .price = Price{18740},
                                 .total_qty = one_too_many, .arrival_time = Timestamp{4ns}}),
              ModifyResult::QuantityTooLarge);
    EXPECT_EQ(book.find_order(OrderId{1})->open_qty, Qty{60});
}

// As with a zero quantity: "too large" would tell another firm that #1 exists.
TEST_F(QuantityLimitBook, AnotherOwnerIsAnsweredBeforeTheQuantityIsChecked) {
    const BookSnapshot before = book.snapshot();
    EXPECT_EQ(book.modify_order({.id = OrderId{1}, .owner = other_owner, .price = Price{18740},
                                 .total_qty = one_too_many, .arrival_time = Timestamp{3ns}}),
              ModifyResult::UnknownOrderId);
    expect_only_refused(Operation::Modify, OrderId{1}, ModifyResult::UnknownOrderId, before);
}

TEST_F(QuantityLimitBook, ApplyAddIsRefused) {
    const BookSnapshot before = book.snapshot();
    EXPECT_EQ(book.apply_add(OrderId{3}, Side::Buy, Price{18740}, one_too_many, Timestamp{3ns}),
              ApplyAddResult::QuantityTooLarge);
    expect_only_refused(Operation::ApplyAdd, OrderId{3}, ApplyAddResult::QuantityTooLarge, before);
}

TEST_F(QuantityLimitBook, ApplyModifyIsRefused) {
    const BookSnapshot before = book.snapshot();
    EXPECT_EQ(book.apply_modify(OrderId{1}, Price{18741}, one_too_many, Timestamp{3ns}),
              ApplyModifyResult::QuantityTooLarge);
    expect_only_refused(Operation::ApplyModify, OrderId{1}, ApplyModifyResult::QuantityTooLarge,
                        before);
}

// The refusal names the old id, and the old order is still there.
TEST_F(QuantityLimitBook, ApplyReplaceIsRefused) {
    const BookSnapshot before = book.snapshot();
    EXPECT_EQ(book.apply_replace(OrderId{1}, OrderId{3}, Price{18741}, one_too_many,
                                 Timestamp{3ns}),
              ApplyReplaceResult::QuantityTooLarge);
    expect_only_refused(Operation::ApplyReplace, OrderId{1}, ApplyReplaceResult::QuantityTooLarge,
                        before);
}
