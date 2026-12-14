// Owners: every trader order belongs to a firm; a trader call acts only on its own firm's orders.
//
// Every expected result below is worked by hand from these rules:
// - a trader call (submit, cancel, modify) must name an owner; no_owner is refused with
//   InvalidOwnerId, before anything else is looked at (a submit checks its order id first);
// - a cancel or modify of another owner's order is answered UnknownOrderId: the same result and
//   the same event as for an id that is not in the book, so a firm learns nothing about another
//   firm's orders;
// - the owner is checked before the request's content, for the same reason;
// - a feed order (apply_add) has no owner, so no trader call can touch it;
// - the order keeps its owner while it rests: through a modify (trader's or feed's) that moves it,
//   and through a feed's replace (the same order under a new id);
// - order ids belong to the whole book, not to an owner: the gateway hands them out;
// - no event carries the owner; refusals send the usual OrderRejected.
// The tests' orders belong to test_owner (MatchingBook's rest() sets it); other_owner is a second
// firm.

#include <chrono>
#include <vector>

#include <gtest/gtest.h>

#include "orderbook/book/order_book.hpp"
#include "test_utils.hpp"

using namespace std::chrono_literals;
using namespace orderbook::core;
using orderbook::book::ApplyAddResult;
using orderbook::book::ApplyModifyResult;
using orderbook::book::ApplyReplaceResult;
using orderbook::book::BookEvent;
using orderbook::book::CancelResult;
using orderbook::book::ModifyResult;
using orderbook::book::Operation;
using orderbook::book::OrderBook;
using orderbook::book::OrderRejected;
using orderbook::book::SubmitResult;

using test_utils::other_owner;
using test_utils::test_owner;

class OwnerBook : public test_utils::MatchingBook {};

// ---------- An owner is required ----------

TEST_F(OwnerBook, SubmitWithoutAnOwnerIsRefused) {
    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = no_owner, .side = Side::Buy,
                                 .price = Price{18740}, .total_qty = Qty{100},
                                 .arrival_time = Timestamp{1ns}}),
              SubmitResult::InvalidOwnerId);

    const std::vector<BookEvent> expected{
        OrderRejected{.seq = SeqNum{1}, .operation = Operation::Submit, .id = OrderId{1},
                      .reason = SubmitResult::InvalidOwnerId, .last = true},
    };
    EXPECT_EQ(recorder.events, expected);
    EXPECT_FALSE(book.find_order(OrderId{1}).has_value());
}

// The order id is checked first: a request with neither names the id problem.
TEST_F(OwnerBook, SubmitChecksTheOrderIdBeforeTheOwner) {
    EXPECT_EQ(book.submit_order({.id = no_order_id, .owner = no_owner, .side = Side::Buy,
                                 .price = Price{18740}, .total_qty = Qty{100},
                                 .arrival_time = Timestamp{1ns}}),
              SubmitResult::InvalidOrderId);
}

// Refused at the door: the answer is the same whether the order is there (#1) or not (#99).
TEST_F(OwnerBook, CancelWithoutAnOwnerIsRefusedWhetherOrNotTheOrderExists) {
    rest(OrderId{1}, Side::Buy, Price{18740}, Qty{100}, Timestamp{1ns});

    EXPECT_EQ(book.cancel_order({.id = OrderId{1}, .owner = no_owner}),
              CancelResult::InvalidOwnerId);
    EXPECT_EQ(book.cancel_order({.id = OrderId{99}, .owner = no_owner}),
              CancelResult::InvalidOwnerId);

    const std::vector<BookEvent> expected{
        OrderRejected{.seq = SeqNum{2}, .operation = Operation::Cancel, .id = OrderId{1},
                      .reason = CancelResult::InvalidOwnerId, .last = true},
        OrderRejected{.seq = SeqNum{3}, .operation = Operation::Cancel, .id = OrderId{99},
                      .reason = CancelResult::InvalidOwnerId, .last = true},
    };
    EXPECT_EQ(recorder.events, expected);
    ASSERT_TRUE(book.find_order(OrderId{1}).has_value());
    EXPECT_EQ(book.find_order(OrderId{1})->open_qty, Qty{100});
}

TEST_F(OwnerBook, ModifyWithoutAnOwnerIsRefusedWhetherOrNotTheOrderExists) {
    rest(OrderId{1}, Side::Buy, Price{18740}, Qty{100}, Timestamp{1ns});

    EXPECT_EQ(book.modify_order({.id = OrderId{1}, .owner = no_owner, .price = Price{18741},
                                 .total_qty = Qty{100}, .arrival_time = Timestamp{2ns}}),
              ModifyResult::InvalidOwnerId);
    EXPECT_EQ(book.modify_order({.id = OrderId{99}, .owner = no_owner, .price = Price{18741},
                                 .total_qty = Qty{100}, .arrival_time = Timestamp{3ns}}),
              ModifyResult::InvalidOwnerId);

    const std::vector<BookEvent> expected{
        OrderRejected{.seq = SeqNum{2}, .operation = Operation::Modify, .id = OrderId{1},
                      .reason = ModifyResult::InvalidOwnerId, .last = true},
        OrderRejected{.seq = SeqNum{3}, .operation = Operation::Modify, .id = OrderId{99},
                      .reason = ModifyResult::InvalidOwnerId, .last = true},
    };
    EXPECT_EQ(recorder.events, expected);
    EXPECT_EQ(book.find_order(OrderId{1})->price, Price{18740});
}

// ---------- Another owner's order looks like no order ----------

TEST_F(OwnerBook, CancelOfAnotherOwnersOrderAnswersUnknownOrderId) {
    rest(OrderId{1}, Side::Buy, Price{18740}, Qty{100}, Timestamp{1ns});

    EXPECT_EQ(book.cancel_order({.id = OrderId{1}, .owner = other_owner}),
              CancelResult::UnknownOrderId);

    const std::vector<BookEvent> expected{
        OrderRejected{.seq = SeqNum{2}, .operation = Operation::Cancel, .id = OrderId{1},
                      .reason = CancelResult::UnknownOrderId, .last = true},
    };
    EXPECT_EQ(recorder.events, expected);
    ASSERT_TRUE(book.find_order(OrderId{1}).has_value());
    EXPECT_EQ(book.find_order(OrderId{1})->open_qty, Qty{100});
}

// Two books, one event each so far: #1 rests in the first (test_owner's), #5 in the second. The
// second firm's cancel of #1 gets the same answer and the same event from both.
TEST_F(OwnerBook, AnotherOwnersCancelLooksExactlyLikeAMissingOrder) {
    test_utils::RecordingListener other_recorder;
    OrderBook other_book{other_recorder};
    rest(OrderId{1}, Side::Buy, Price{18740}, Qty{100}, Timestamp{1ns});
    ASSERT_EQ(other_book.apply_add(OrderId{5}, Side::Buy, Price{18740}, Qty{100},
                                   Timestamp{1ns}),
              ApplyAddResult::Accepted);
    other_recorder.events.clear();

    EXPECT_EQ(book.cancel_order({.id = OrderId{1}, .owner = other_owner}),
              other_book.cancel_order({.id = OrderId{1}, .owner = other_owner}));
    EXPECT_EQ(recorder.events, other_recorder.events);
}

TEST_F(OwnerBook, ModifyOfAnotherOwnersOrderAnswersUnknownOrderId) {
    rest(OrderId{1}, Side::Buy, Price{18740}, Qty{100}, Timestamp{1ns});

    EXPECT_EQ(book.modify_order({.id = OrderId{1}, .owner = other_owner, .price = Price{18741},
                                 .total_qty = Qty{60}, .arrival_time = Timestamp{2ns}}),
              ModifyResult::UnknownOrderId);

    const std::vector<BookEvent> expected{
        OrderRejected{.seq = SeqNum{2}, .operation = Operation::Modify, .id = OrderId{1},
                      .reason = ModifyResult::UnknownOrderId, .last = true},
    };
    EXPECT_EQ(recorder.events, expected);
    const auto order = book.find_order(OrderId{1});
    ASSERT_TRUE(order.has_value());
    EXPECT_EQ(order->price, Price{18740});
    EXPECT_EQ(order->open_qty, Qty{100});
    EXPECT_EQ(order->arrival_time, Timestamp{1ns});
}

// A zero quantity would be ZeroQuantity for the owner; answering that to another firm would tell
// it that #1 exists. The owner is checked first.
TEST_F(OwnerBook, AnotherOwnerIsAnsweredBeforeTheRequestIsChecked) {
    rest(OrderId{1}, Side::Buy, Price{18740}, Qty{100}, Timestamp{1ns});

    EXPECT_EQ(book.modify_order({.id = OrderId{1}, .owner = other_owner, .price = Price{18740},
                                 .total_qty = Qty{0}, .arrival_time = Timestamp{2ns}}),
              ModifyResult::UnknownOrderId);
}

// A feed order has no owner, so it is nobody's to cancel or modify.
TEST_F(OwnerBook, TraderCallsCannotTouchAFeedOrder) {
    ASSERT_EQ(book.apply_add(OrderId{1}, Side::Buy, Price{18740}, Qty{100}, Timestamp{1ns}),
              ApplyAddResult::Accepted);

    EXPECT_EQ(book.cancel_order({.id = OrderId{1}, .owner = test_owner}),
              CancelResult::UnknownOrderId);
    EXPECT_EQ(book.modify_order({.id = OrderId{1}, .owner = test_owner, .price = Price{18741},
                                 .total_qty = Qty{100}, .arrival_time = Timestamp{2ns}}),
              ModifyResult::UnknownOrderId);
    EXPECT_EQ(book.find_order(OrderId{1})->open_qty, Qty{100});
}

// ---------- The order keeps its owner ----------

TEST_F(OwnerBook, FeedOrdersHaveNoOwner) {
    ASSERT_EQ(book.apply_add(OrderId{1}, Side::Buy, Price{18740}, Qty{100}, Timestamp{1ns}),
              ApplyAddResult::Accepted);

    EXPECT_EQ(book.find_order(OrderId{1})->owner, no_owner);
}

TEST_F(OwnerBook, SubmitStoresTheRequestsOwner) {
    ASSERT_EQ(book.submit_order({.id = OrderId{1}, .owner = other_owner, .side = Side::Buy,
                                 .price = Price{18740}, .total_qty = Qty{100},
                                 .arrival_time = Timestamp{1ns}}),
              SubmitResult::Rested);

    EXPECT_EQ(book.find_order(OrderId{1})->owner, other_owner);
}

// The modify takes #1 out and puts it back at the new price; it comes back with its owner.
TEST_F(OwnerBook, AModifyThatMovesTheOrderKeepsItsOwner) {
    rest(OrderId{1}, Side::Buy, Price{18740}, Qty{100}, Timestamp{1ns});

    ASSERT_EQ(book.modify_order({.id = OrderId{1}, .owner = test_owner, .price = Price{18741},
                                 .total_qty = Qty{100}, .arrival_time = Timestamp{2ns}}),
              ModifyResult::LostPriority);

    EXPECT_EQ(book.find_order(OrderId{1})->owner, test_owner);
}

// A feed's replace is the same order under a new id: #7 is still test_owner's, as it keeps the
// side.
TEST_F(OwnerBook, AFeedReplaceKeepsTheOwner) {
    rest(OrderId{1}, Side::Buy, Price{18740}, Qty{100}, Timestamp{1ns});

    ASSERT_EQ(book.apply_replace(OrderId{1}, OrderId{7}, Price{18741}, Qty{80}, Timestamp{2ns}),
              ApplyReplaceResult::Replaced);

    EXPECT_EQ(book.find_order(OrderId{7})->owner, test_owner);
}

// A feed's modify that moves #1 takes it out and puts it back; it comes back with its owner.
TEST_F(OwnerBook, AFeedModifyThatMovesTheOrderKeepsItsOwner) {
    rest(OrderId{1}, Side::Buy, Price{18740}, Qty{100}, Timestamp{1ns});

    ASSERT_EQ(book.apply_modify(OrderId{1}, Price{18741}, Qty{100}, Timestamp{2ns}),
              ApplyModifyResult::Modified);

    EXPECT_EQ(book.find_order(OrderId{1})->owner, test_owner);
}

// Ids belong to the book: another firm cannot reuse #1. The gateway hands out the ids, so this
// answer never reaches a trader.
TEST_F(OwnerBook, OrderIdsAreSharedByAllOwners) {
    rest(OrderId{1}, Side::Buy, Price{18740}, Qty{100}, Timestamp{1ns});

    EXPECT_EQ(book.submit_order({.id = OrderId{1}, .owner = other_owner, .side = Side::Sell,
                                 .price = Price{18745}, .total_qty = Qty{50},
                                 .arrival_time = Timestamp{2ns}}),
              SubmitResult::DuplicateOrderId);
}
