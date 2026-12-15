// Self-match prevention: a firm's incoming order does not trade with the same firm's resting order.
//
// Every expected result below is worked by hand from these rules (decision 0030):
// - the taker's request may name a mode; with none, the book's BookConfig default applies; with
//   neither, there is no prevention and the two orders trade;
// - a self-match is the same owner and, when both orders carry a group, the same group; feed
//   orders (no owner) never self-match;
// - checked order by order, as the taker reaches each resting order; trades before it stand;
// - CancelNewest: the taker's remaining quantity is cancelled; the resting order is untouched;
// - CancelOldest: the resting order is removed entirely; the taker carries on and may rest;
// - CancelBoth: the resting order is removed and the taker's remaining quantity is cancelled;
// - Decrement: both shrink by the smaller quantity, nothing trades; the smaller order goes (both
//   when equal); a taker with quantity left carries on. Nothing traded, so the order's total
//   (open + executed) drops: a decremented taker that then trades the rest is Filled;
// - reporting: RemoveReason, ReduceReason and EndReason SelfMatch; OrderEnded's unfilled_qty is
//   what was still open when it ended; results keep their meanings (a taker cut short is
//   Cancelled);
// - a FOK fills completely or is killed untouched, prevention included: under CancelOldest the
//   firm's own orders are skipped when counting, under the other modes counting stops at the first;
// - the group stays with the order: a submit stores it, and every rebuild copies it.
// The taker's firm is test_owner (MatchingBook's rest() gives it each resting order); other_owner
// is another firm.

#include <chrono>
#include <optional>
#include <vector>

#include <gtest/gtest.h>

#include "orderbook/book/order_book.hpp"
#include "test_utils.hpp"

using namespace std::chrono_literals;
using namespace orderbook::core;
using orderbook::book::ApplyAddResult;
using orderbook::book::ApplyModifyResult;
using orderbook::book::ApplyReplaceResult;
using orderbook::book::BookConfig;
using orderbook::book::BookEvent;
using orderbook::book::EndReason;
using orderbook::book::ModifyResult;
using orderbook::book::no_self_match_group;
using orderbook::book::OrderAccepted;
using orderbook::book::OrderAdded;
using orderbook::book::OrderBook;
using orderbook::book::OrderBookTestAccess;
using orderbook::book::OrderEnded;
using orderbook::book::OrderModified;
using orderbook::book::OrderReduced;
using orderbook::book::OrderRemoved;
using orderbook::book::OrderRequest;
using orderbook::book::OrderType;
using orderbook::book::ReduceReason;
using orderbook::book::RemoveReason;
using orderbook::book::SelfMatchGroup;
using orderbook::book::SelfMatchMode;
using orderbook::book::SubmitResult;
using orderbook::book::TimeInForce;
using orderbook::book::Trade;

using test_utils::other_owner;
using test_utils::test_owner;

class SelfMatchBook : public test_utils::MatchingBook {
protected:
    // rest() gives the order to test_owner, the taker's firm; this gives it to another firm.
    void rest_other(OrderId id, Side side, Price price, Qty open_qty, Timestamp time) {
        rest(id, side, price, open_qty, time);
        test_utils::set_owner(book, id, other_owner);
    }
    void set_group(OrderId id, SelfMatchGroup group) {
        OrderBookTestAccess::orders_by_id(book).at(id)->self_match_group = group;
    }

    // asks 18745: #1 another firm's (30), then #2 the taker's firm's own (40)
    // asks 18746: #3 another firm's (50)                                 (sequence numbers 1-3)
    void rest_asks() {
        rest_other(OrderId{1}, Side::Sell, Price{18745}, Qty{30}, Timestamp{1ns});
        rest(OrderId{2}, Side::Sell, Price{18745}, Qty{40}, Timestamp{2ns});
        rest_other(OrderId{3}, Side::Sell, Price{18746}, Qty{50}, Timestamp{3ns});
    }

    // The taker's firm's buy #10, arriving at 9 ns.
    static OrderRequest buy(Price price, Qty qty, std::optional<SelfMatchMode> mode,
                            TimeInForce time_in_force = TimeInForce::GFD,
                            SelfMatchGroup group = no_self_match_group) {
        return {.id = OrderId{10}, .owner = test_owner, .side = Side::Buy, .price = price,
                .total_qty = qty, .arrival_time = Timestamp{9ns}, .time_in_force = time_in_force,
                .self_match = mode, .self_match_group = group};
    }
    static OrderAccepted accepted(SeqNum seq, Price price, Qty qty,
                                  TimeInForce time_in_force = TimeInForce::GFD) {
        return {.seq = seq, .id = OrderId{10}, .price = price, .total_qty = qty,
                .arrival_time = Timestamp{9ns}, .side = Side::Buy,
                .time_in_force = time_in_force, .last = false};
    }

    // On rest_asks(), #10 first trades all of #1: the trade and #1's removal (seq 5 and 6).
    static std::vector<BookEvent> takes_first_ask(Qty total_qty) {
        return {
            accepted(SeqNum{4}, Price{18746}, total_qty),
            Trade{.seq = SeqNum{5}, .trade_id = TradeId{1}, .maker_id = OrderId{1},
                  .taker_id = OrderId{10}, .price = Price{18745}, .qty = Qty{30},
                  .aggressor = Side::Buy, .last = false},
            OrderRemoved{.seq = SeqNum{6}, .id = OrderId{1}, .side = Side::Sell,
                         .price = Price{18745}, .open_qty = Qty{30},
                         .reason = RemoveReason::Filled, .last = false},
        };
    }
};

// ---------- The four modes, on rest_asks() with a buy #10 up to 18746 ----------

// #10 trades 30 with #1, meets #2 (its own firm's) and stops: its other 70 are cancelled. #2 and
// #3 are untouched.
TEST_F(SelfMatchBook, CancelNewestCancelsTheRestOfTheTaker) {
    rest_asks();

    EXPECT_EQ(book.submit_order(buy(Price{18746}, Qty{100}, SelfMatchMode::CancelNewest)),
              SubmitResult::Cancelled);

    auto expected = takes_first_ask(Qty{100});
    expected.push_back(OrderEnded{.seq = SeqNum{7}, .id = OrderId{10}, .unfilled_qty = Qty{70},
                                  .reason = EndReason::SelfMatch, .last = true});
    EXPECT_EQ(recorder.events, expected);
    EXPECT_EQ(book.find_order(OrderId{2})->open_qty, Qty{40});
    EXPECT_EQ(book.depth_at(Side::Sell, Price{18746}), Qty{50});
    expect_sound_book();
}

// #2 is removed whole; #10 carries on, trades all 50 of #3, and its last 20 rest at 18746.
TEST_F(SelfMatchBook, CancelOldestRemovesTheRestingOrderAndCarriesOn) {
    rest_asks();

    EXPECT_EQ(book.submit_order(buy(Price{18746}, Qty{100}, SelfMatchMode::CancelOldest)),
              SubmitResult::PartiallyFilled);

    auto expected = takes_first_ask(Qty{100});
    expected.push_back(OrderRemoved{.seq = SeqNum{7}, .id = OrderId{2}, .side = Side::Sell,
                                    .price = Price{18745}, .open_qty = Qty{40},
                                    .reason = RemoveReason::SelfMatch, .last = false});
    expected.push_back(Trade{.seq = SeqNum{8}, .trade_id = TradeId{2}, .maker_id = OrderId{3},
                             .taker_id = OrderId{10}, .price = Price{18746}, .qty = Qty{50},
                             .aggressor = Side::Buy, .last = false});
    expected.push_back(OrderRemoved{.seq = SeqNum{9}, .id = OrderId{3}, .side = Side::Sell,
                                    .price = Price{18746}, .open_qty = Qty{50},
                                    .reason = RemoveReason::Filled, .last = false});
    expected.push_back(OrderAdded{.seq = SeqNum{10}, .id = OrderId{10}, .side = Side::Buy,
                                  .price = Price{18746}, .open_qty = Qty{20}, .last = true});
    EXPECT_EQ(recorder.events, expected);
    EXPECT_EQ(book.find_order(OrderId{10})->executed_qty, Qty{80});
    expect_sound_book();
}

// #2 is removed and #10's other 70 are cancelled; #3 is untouched.
TEST_F(SelfMatchBook, CancelBothRemovesTheRestingOrderAndCancelsTheTaker) {
    rest_asks();

    EXPECT_EQ(book.submit_order(buy(Price{18746}, Qty{100}, SelfMatchMode::CancelBoth)),
              SubmitResult::Cancelled);

    auto expected = takes_first_ask(Qty{100});
    expected.push_back(OrderRemoved{.seq = SeqNum{7}, .id = OrderId{2}, .side = Side::Sell,
                                    .price = Price{18745}, .open_qty = Qty{40},
                                    .reason = RemoveReason::SelfMatch, .last = false});
    expected.push_back(OrderEnded{.seq = SeqNum{8}, .id = OrderId{10}, .unfilled_qty = Qty{70},
                                  .reason = EndReason::SelfMatch, .last = true});
    EXPECT_EQ(recorder.events, expected);
    EXPECT_EQ(book.depth_at(Side::Sell, Price{18746}), Qty{50});
    expect_sound_book();
}

// #10 (130) trades 30 with #1, leaving 100. #2 (40) is smaller: both lose 40, so #2 goes and #10
// has 60. #10 trades 50 with #3 and its last 10 rest. Its total is now 90: 80 traded + 10 open.
TEST_F(SelfMatchBook, DecrementRemovesTheSmallerRestingOrderAndCarriesOn) {
    rest_asks();

    EXPECT_EQ(book.submit_order(buy(Price{18746}, Qty{130}, SelfMatchMode::Decrement)),
              SubmitResult::PartiallyFilled);

    auto expected = takes_first_ask(Qty{130});
    expected.push_back(OrderRemoved{.seq = SeqNum{7}, .id = OrderId{2}, .side = Side::Sell,
                                    .price = Price{18745}, .open_qty = Qty{40},
                                    .reason = RemoveReason::SelfMatch, .last = false});
    expected.push_back(Trade{.seq = SeqNum{8}, .trade_id = TradeId{2}, .maker_id = OrderId{3},
                             .taker_id = OrderId{10}, .price = Price{18746}, .qty = Qty{50},
                             .aggressor = Side::Buy, .last = false});
    expected.push_back(OrderRemoved{.seq = SeqNum{9}, .id = OrderId{3}, .side = Side::Sell,
                                    .price = Price{18746}, .open_qty = Qty{50},
                                    .reason = RemoveReason::Filled, .last = false});
    expected.push_back(OrderAdded{.seq = SeqNum{10}, .id = OrderId{10}, .side = Side::Buy,
                                  .price = Price{18746}, .open_qty = Qty{10}, .last = true});
    EXPECT_EQ(recorder.events, expected);
    EXPECT_EQ(book.find_order(OrderId{10})->executed_qty, Qty{80});
    expect_sound_book();
}

// #10 (100): 30 traded with #1, 40 decremented against #2, the last 30 traded with #3. Nothing is
// left and the decrement lowered its total to 60, all traded: Filled.
TEST_F(SelfMatchBook, ADecrementedTakerThatTradesTheRestIsFilled) {
    rest_asks();

    EXPECT_EQ(book.submit_order(buy(Price{18746}, Qty{100}, SelfMatchMode::Decrement)),
              SubmitResult::Filled);

    auto expected = takes_first_ask(Qty{100});
    expected.push_back(OrderRemoved{.seq = SeqNum{7}, .id = OrderId{2}, .side = Side::Sell,
                                    .price = Price{18745}, .open_qty = Qty{40},
                                    .reason = RemoveReason::SelfMatch, .last = false});
    expected.push_back(Trade{.seq = SeqNum{8}, .trade_id = TradeId{2}, .maker_id = OrderId{3},
                             .taker_id = OrderId{10}, .price = Price{18746}, .qty = Qty{30},
                             .aggressor = Side::Buy, .last = false});
    expected.push_back(OrderReduced{.seq = SeqNum{9}, .id = OrderId{3}, .side = Side::Sell,
                                    .price = Price{18746}, .open_qty = Qty{20}, .by = Qty{30},
                                    .reason = ReduceReason::Filled, .last = false});
    expected.push_back(OrderEnded{.seq = SeqNum{10}, .id = OrderId{10}, .unfilled_qty = Qty{0},
                                  .reason = EndReason::Filled, .last = true});
    EXPECT_EQ(recorder.events, expected);
    expect_sound_book();
}

// The taker (25) is smaller than its own resting #2 (40): #2 keeps 15 and its place; the taker is
// used up without trading.
TEST_F(SelfMatchBook, DecrementReducesALargerRestingOrder) {
    rest(OrderId{2}, Side::Sell, Price{18745}, Qty{40}, Timestamp{1ns});

    EXPECT_EQ(book.submit_order(buy(Price{18745}, Qty{25}, SelfMatchMode::Decrement)),
              SubmitResult::Cancelled);

    const std::vector<BookEvent> expected{
        accepted(SeqNum{2}, Price{18745}, Qty{25}),
        OrderReduced{.seq = SeqNum{3}, .id = OrderId{2}, .side = Side::Sell, .price = Price{18745},
                     .open_qty = Qty{15}, .by = Qty{25}, .reason = ReduceReason::SelfMatch,
                     .last = false},
        OrderEnded{.seq = SeqNum{4}, .id = OrderId{10}, .unfilled_qty = Qty{0},
                   .reason = EndReason::SelfMatch, .last = true},
    };
    EXPECT_EQ(recorder.events, expected);
    const auto resting = book.find_order(OrderId{2});
    ASSERT_TRUE(resting.has_value());
    EXPECT_EQ(resting->open_qty, Qty{15});
    EXPECT_EQ(resting->executed_qty, Qty{0});  // nothing traded
    expect_sound_book();
}

TEST_F(SelfMatchBook, DecrementOfEqualSizesRemovesBoth) {
    rest(OrderId{2}, Side::Sell, Price{18745}, Qty{40}, Timestamp{1ns});

    EXPECT_EQ(book.submit_order(buy(Price{18745}, Qty{40}, SelfMatchMode::Decrement)),
              SubmitResult::Cancelled);

    const std::vector<BookEvent> expected{
        accepted(SeqNum{2}, Price{18745}, Qty{40}),
        OrderRemoved{.seq = SeqNum{3}, .id = OrderId{2}, .side = Side::Sell, .price = Price{18745},
                     .open_qty = Qty{40}, .reason = RemoveReason::SelfMatch, .last = false},
        OrderEnded{.seq = SeqNum{4}, .id = OrderId{10}, .unfilled_qty = Qty{0},
                   .reason = EndReason::SelfMatch, .last = true},
    };
    EXPECT_EQ(recorder.events, expected);
    EXPECT_FALSE(book.best_ask().has_value());
}

// #10 (50) trades 30 with #1 and has 20 left, less than #2's 40: both lose 20, never 40. #2 keeps
// 20 and #10 is used up.
TEST_F(SelfMatchBook, DecrementCutsOnlyWhatTheTakerHasLeft) {
    rest_asks();

    EXPECT_EQ(book.submit_order(buy(Price{18746}, Qty{50}, SelfMatchMode::Decrement)),
              SubmitResult::Cancelled);

    auto expected = takes_first_ask(Qty{50});
    expected.push_back(OrderReduced{.seq = SeqNum{7}, .id = OrderId{2}, .side = Side::Sell,
                                    .price = Price{18745}, .open_qty = Qty{20}, .by = Qty{20},
                                    .reason = ReduceReason::SelfMatch, .last = false});
    expected.push_back(OrderEnded{.seq = SeqNum{8}, .id = OrderId{10}, .unfilled_qty = Qty{0},
                                  .reason = EndReason::SelfMatch, .last = true});
    EXPECT_EQ(recorder.events, expected);
    expect_sound_book();
}

// #10 (100) loses 40 against #2 and rests its other 60. Nothing traded: Rested, executed 0.
TEST_F(SelfMatchBook, ADecrementedTakerThatNeverTradedIsRested) {
    rest(OrderId{2}, Side::Sell, Price{18745}, Qty{40}, Timestamp{1ns});

    EXPECT_EQ(book.submit_order(buy(Price{18745}, Qty{100}, SelfMatchMode::Decrement)),
              SubmitResult::Rested);

    const auto resting = book.find_order(OrderId{10});
    ASSERT_TRUE(resting.has_value());
    EXPECT_EQ(resting->open_qty, Qty{60});
    EXPECT_EQ(resting->executed_qty, Qty{0});
    expect_sound_book();
}

// A market order cut short by its own firm's order ends for that reason, not NoLiquidity.
TEST_F(SelfMatchBook, AMarketOrderStoppedByItsOwnFirmEndsAsSelfMatch) {
    rest(OrderId{2}, Side::Sell, Price{18745}, Qty{40}, Timestamp{1ns});

    EXPECT_EQ(book.submit_order({.id = OrderId{10}, .owner = test_owner, .side = Side::Buy,
                                 .order_type = OrderType::Market, .price = std::nullopt,
                                 .total_qty = Qty{40}, .arrival_time = Timestamp{9ns},
                                 .self_match = SelfMatchMode::CancelNewest}),
              SubmitResult::Cancelled);

    ASSERT_FALSE(recorder.events.empty());
    const BookEvent expected = OrderEnded{.seq = SeqNum{3}, .id = OrderId{10},
                                          .unfilled_qty = Qty{40},
                                          .reason = EndReason::SelfMatch, .last = true};
    EXPECT_EQ(recorder.events.back(), expected);
    EXPECT_EQ(book.find_order(OrderId{2})->open_qty, Qty{40});
}

// ---------- Which orders count as the same firm's ----------

// With no mode in the request and no default in the book, nothing is prevented.
TEST_F(SelfMatchBook, WithNoModeAndNoDefaultTheyTrade) {
    rest(OrderId{2}, Side::Sell, Price{18745}, Qty{40}, Timestamp{1ns});

    EXPECT_EQ(book.submit_order(buy(Price{18745}, Qty{40}, std::nullopt)), SubmitResult::Filled);
    EXPECT_FALSE(book.best_ask().has_value());
}

// A feed order has no owner, so it is never the taker's own.
TEST_F(SelfMatchBook, AFeedOrderNeverSelfMatches) {
    ASSERT_EQ(book.apply_add(OrderId{2}, Side::Sell, Price{18745}, Qty{40}, Timestamp{1ns}),
              ApplyAddResult::Accepted);

    EXPECT_EQ(book.submit_order(buy(Price{18745}, Qty{40}, SelfMatchMode::CancelNewest)),
              SubmitResult::Filled);
}

// Two desks of one firm with different groups may trade with each other.
TEST_F(SelfMatchBook, DifferentGroupsOfOneFirmTrade) {
    rest(OrderId{2}, Side::Sell, Price{18745}, Qty{40}, Timestamp{1ns});
    set_group(OrderId{2}, SelfMatchGroup{1});

    EXPECT_EQ(book.submit_order(buy(Price{18745}, Qty{40}, SelfMatchMode::CancelNewest,
                                    TimeInForce::GFD, SelfMatchGroup{2})),
              SubmitResult::Filled);
}

TEST_F(SelfMatchBook, TheSameGroupIsPrevented) {
    rest(OrderId{2}, Side::Sell, Price{18745}, Qty{40}, Timestamp{1ns});
    set_group(OrderId{2}, SelfMatchGroup{1});

    EXPECT_EQ(book.submit_order(buy(Price{18745}, Qty{40}, SelfMatchMode::CancelNewest,
                                    TimeInForce::GFD, SelfMatchGroup{1})),
              SubmitResult::Cancelled);
    EXPECT_EQ(book.find_order(OrderId{2})->open_qty, Qty{40});
}

// The groups are compared only when both orders carry one: a group on one side only does not
// exempt the pair. Each cancelled submit leaves the book as it was, so #10 can be sent again.
TEST_F(SelfMatchBook, AGroupOnOneSideOnlyIsStillPrevented) {
    rest(OrderId{2}, Side::Sell, Price{18745}, Qty{40}, Timestamp{1ns});
    set_group(OrderId{2}, SelfMatchGroup{1});

    EXPECT_EQ(book.submit_order(buy(Price{18745}, Qty{40}, SelfMatchMode::CancelNewest)),
              SubmitResult::Cancelled);

    set_group(OrderId{2}, no_self_match_group);
    EXPECT_EQ(book.submit_order(buy(Price{18745}, Qty{40}, SelfMatchMode::CancelNewest,
                                    TimeInForce::GFD, SelfMatchGroup{1})),
              SubmitResult::Cancelled);
    EXPECT_EQ(book.find_order(OrderId{2})->open_qty, Qty{40});
}

// ---------- The book's default ----------

// The venue's default applies when the request names no mode.
TEST_F(SelfMatchBook, TheBooksDefaultAppliesWhenTheRequestHasNoMode) {
    OrderBook venue{recorder, BookConfig{.self_match_default = SelfMatchMode::CancelNewest}};
    ASSERT_EQ(venue.apply_add(OrderId{2}, Side::Sell, Price{18745}, Qty{40}, Timestamp{1ns}),
              ApplyAddResult::Accepted);
    test_utils::set_owner(venue, OrderId{2}, test_owner);

    EXPECT_EQ(venue.submit_order(buy(Price{18745}, Qty{40}, std::nullopt)),
              SubmitResult::Cancelled);
    EXPECT_EQ(venue.find_order(OrderId{2})->open_qty, Qty{40});
}

// The request's own mode wins over the default: #2 is removed and #10 rests.
TEST_F(SelfMatchBook, TheRequestsModeWinsOverTheDefault) {
    OrderBook venue{recorder, BookConfig{.self_match_default = SelfMatchMode::CancelNewest}};
    ASSERT_EQ(venue.apply_add(OrderId{2}, Side::Sell, Price{18745}, Qty{40}, Timestamp{1ns}),
              ApplyAddResult::Accepted);
    test_utils::set_owner(venue, OrderId{2}, test_owner);
    recorder.events.clear();

    EXPECT_EQ(venue.submit_order(buy(Price{18745}, Qty{40}, SelfMatchMode::CancelOldest)),
              SubmitResult::Rested);

    const std::vector<BookEvent> expected{
        accepted(SeqNum{2}, Price{18745}, Qty{40}),
        OrderRemoved{.seq = SeqNum{3}, .id = OrderId{2}, .side = Side::Sell, .price = Price{18745},
                     .open_qty = Qty{40}, .reason = RemoveReason::SelfMatch, .last = false},
        OrderAdded{.seq = SeqNum{4}, .id = OrderId{10}, .side = Side::Buy, .price = Price{18745},
                   .open_qty = Qty{40}, .last = true},
    };
    EXPECT_EQ(recorder.events, expected);
}

// ---------- A crossing modify is a taker too ----------

// #1 (buy 30 @ 18740) moves up to 18746, where its own firm's #2 rests: it is taken out, meets #2
// and is cancelled. #2 is untouched.
TEST_F(SelfMatchBook, ACrossingModifyIsPreventedToo) {
    rest(OrderId{2}, Side::Sell, Price{18746}, Qty{40}, Timestamp{1ns});
    rest(OrderId{1}, Side::Buy, Price{18740}, Qty{30}, Timestamp{2ns});

    EXPECT_EQ(book.modify_order({.id = OrderId{1}, .owner = test_owner, .price = Price{18746},
                                 .total_qty = Qty{30}, .arrival_time = Timestamp{9ns},
                                 .self_match = SelfMatchMode::CancelNewest}),
              ModifyResult::Cancelled);

    const std::vector<BookEvent> expected{
        OrderModified{.seq = SeqNum{3}, .id = OrderId{1}, .price = Price{18746},
                      .open_qty = Qty{30}, .arrival_time = Timestamp{9ns}, .side = Side::Buy,
                      .last = false},
        OrderRemoved{.seq = SeqNum{4}, .id = OrderId{1}, .side = Side::Buy, .price = Price{18740},
                     .open_qty = Qty{30}, .reason = RemoveReason::Modified, .last = false},
        OrderEnded{.seq = SeqNum{5}, .id = OrderId{1}, .unfilled_qty = Qty{30},
                   .reason = EndReason::SelfMatch, .last = true},
    };
    EXPECT_EQ(recorder.events, expected);
    EXPECT_EQ(book.find_order(OrderId{2})->open_qty, Qty{40});
    expect_sound_book();
}

// #1 (buy 100) moves up to 18746, loses 40 against its own firm's #2 and rests its other 60.
// Nothing traded: LostPriority, executed 0.
TEST_F(SelfMatchBook, ADecrementedModifyThatNeverTradedOnlyLosesPriority) {
    rest(OrderId{2}, Side::Sell, Price{18746}, Qty{40}, Timestamp{1ns});
    rest(OrderId{1}, Side::Buy, Price{18740}, Qty{100}, Timestamp{2ns});

    EXPECT_EQ(book.modify_order({.id = OrderId{1}, .owner = test_owner, .price = Price{18746},
                                 .total_qty = Qty{100}, .arrival_time = Timestamp{9ns},
                                 .self_match = SelfMatchMode::Decrement}),
              ModifyResult::LostPriority);

    const auto resting = book.find_order(OrderId{1});
    ASSERT_TRUE(resting.has_value());
    EXPECT_EQ(resting->open_qty, Qty{60});
    EXPECT_EQ(resting->executed_qty, Qty{0});
    expect_sound_book();
}

// ---------- FOK: all or nothing, prevention included ----------
// asks 18745: #2 own (40), then #3 another firm's (50). A FOK buy of 50 @ 18745.

class SelfMatchFokBook : public SelfMatchBook {
protected:
    void rest_own_first() {
        rest(OrderId{2}, Side::Sell, Price{18745}, Qty{40}, Timestamp{1ns});
        rest_other(OrderId{3}, Side::Sell, Price{18745}, Qty{50}, Timestamp{2ns});
    }
    // Cancelled alone does not say who stopped the FOK: matching would also cancel it, with the
    // reason SelfMatch. The check before matching gives InsufficientQty.
    void expect_ended_before_matching() const {
        ASSERT_EQ(recorder.events.size(), 2u);
        const BookEvent expected = OrderEnded{.seq = SeqNum{4}, .id = OrderId{10},
                                              .unfilled_qty = Qty{50},
                                              .reason = EndReason::InsufficientQty, .last = true};
        EXPECT_EQ(recorder.events.back(), expected);
    }
    // The FOK cannot fill: it ends at once and the book is untouched.
    void expect_killed_untouched(SelfMatchMode mode) {
        rest_own_first();

        EXPECT_EQ(book.submit_order(buy(Price{18745}, Qty{50}, mode, TimeInForce::FOK)),
                  SubmitResult::Cancelled);

        const std::vector<BookEvent> expected{
            accepted(SeqNum{3}, Price{18745}, Qty{50}, TimeInForce::FOK),
            OrderEnded{.seq = SeqNum{4}, .id = OrderId{10}, .unfilled_qty = Qty{50},
                       .reason = EndReason::InsufficientQty, .last = true},
        };
        EXPECT_EQ(recorder.events, expected);
        EXPECT_EQ(book.depth_at(Side::Sell, Price{18745}), Qty{90});
    }
};

// #2 will be removed, so only #3 counts: 50 is enough.
TEST_F(SelfMatchFokBook, UnderCancelOldestTheFirmsOwnOrdersAreSkipped) {
    rest_own_first();

    EXPECT_EQ(book.submit_order(buy(Price{18745}, Qty{50}, SelfMatchMode::CancelOldest,
                                    TimeInForce::FOK)),
              SubmitResult::Filled);

    const std::vector<BookEvent> expected{
        accepted(SeqNum{3}, Price{18745}, Qty{50}, TimeInForce::FOK),
        OrderRemoved{.seq = SeqNum{4}, .id = OrderId{2}, .side = Side::Sell, .price = Price{18745},
                     .open_qty = Qty{40}, .reason = RemoveReason::SelfMatch, .last = false},
        Trade{.seq = SeqNum{5}, .trade_id = TradeId{1}, .maker_id = OrderId{3},
              .taker_id = OrderId{10}, .price = Price{18745}, .qty = Qty{50},
              .aggressor = Side::Buy, .last = false},
        OrderRemoved{.seq = SeqNum{6}, .id = OrderId{3}, .side = Side::Sell, .price = Price{18745},
                     .open_qty = Qty{50}, .reason = RemoveReason::Filled, .last = false},
        OrderEnded{.seq = SeqNum{7}, .id = OrderId{10}, .unfilled_qty = Qty{0},
                   .reason = EndReason::Filled, .last = true},
    };
    EXPECT_EQ(recorder.events, expected);
}

// #2 comes first and would stop (or shrink) the FOK before it reaches #3: nothing counts.
TEST_F(SelfMatchFokBook, UnderCancelNewestItIsKilledUntouched) {
    expect_killed_untouched(SelfMatchMode::CancelNewest);
}

TEST_F(SelfMatchFokBook, UnderCancelBothItIsKilledUntouched) {
    expect_killed_untouched(SelfMatchMode::CancelBoth);
}

TEST_F(SelfMatchFokBook, UnderDecrementItIsKilledUntouched) {
    expect_killed_untouched(SelfMatchMode::Decrement);
}

// What comes before the firm's first own order still counts: #1 alone fills the FOK.
TEST_F(SelfMatchFokBook, OrdersBeforeTheFirmsOwnStillCount) {
    rest_other(OrderId{1}, Side::Sell, Price{18745}, Qty{50}, Timestamp{1ns});
    rest(OrderId{2}, Side::Sell, Price{18745}, Qty{40}, Timestamp{2ns});

    EXPECT_EQ(book.submit_order(buy(Price{18745}, Qty{50}, SelfMatchMode::CancelNewest,
                                    TimeInForce::FOK)),
              SubmitResult::Filled);
    EXPECT_EQ(book.find_order(OrderId{2})->open_qty, Qty{40});
}

// #1 (30) comes before the firm's own #2; #3 (50) behind it does not count: 30 < 60.
TEST_F(SelfMatchFokBook, CountingStopsAtTheFirmsFirstOwnOrder) {
    rest_other(OrderId{1}, Side::Sell, Price{18745}, Qty{30}, Timestamp{1ns});
    rest(OrderId{2}, Side::Sell, Price{18745}, Qty{40}, Timestamp{2ns});
    rest_other(OrderId{3}, Side::Sell, Price{18745}, Qty{50}, Timestamp{3ns});

    EXPECT_EQ(book.submit_order(buy(Price{18745}, Qty{60}, SelfMatchMode::CancelNewest,
                                    TimeInForce::FOK)),
              SubmitResult::Cancelled);
    EXPECT_EQ(book.depth_at(Side::Sell, Price{18745}), Qty{120});
}

// The firm's own #2 will be removed, so only #3's 50 counts, not the level's 90: 50 < 60.
TEST_F(SelfMatchFokBook, UnderCancelOldestTheFirmsOwnOrdersDoNotCount) {
    rest_own_first();

    EXPECT_EQ(book.submit_order(buy(Price{18745}, Qty{60}, SelfMatchMode::CancelOldest,
                                    TimeInForce::FOK)),
              SubmitResult::Cancelled);
    EXPECT_EQ(book.depth_at(Side::Sell, Price{18745}), Qty{90});
}

// The count stops for good at the firm's first own order: the next price does not count either.
TEST_F(SelfMatchFokBook, AnOwnOrderAtTheBestAskStopsTheCountAtEveryPrice) {
    rest(OrderId{2}, Side::Sell, Price{18745}, Qty{40}, Timestamp{1ns});
    rest_other(OrderId{3}, Side::Sell, Price{18746}, Qty{50}, Timestamp{2ns});

    EXPECT_EQ(book.submit_order(buy(Price{18746}, Qty{50}, SelfMatchMode::CancelNewest,
                                    TimeInForce::FOK)),
              SubmitResult::Cancelled);
    expect_ended_before_matching();
    EXPECT_EQ(book.depth_at(Side::Sell, Price{18746}), Qty{50});
}

// The same on the bid side, where the next price is lower.
TEST_F(SelfMatchFokBook, AnOwnOrderAtTheBestBidStopsTheCountAtEveryPrice) {
    rest(OrderId{2}, Side::Buy, Price{18746}, Qty{40}, Timestamp{1ns});
    rest_other(OrderId{3}, Side::Buy, Price{18745}, Qty{50}, Timestamp{2ns});

    EXPECT_EQ(book.submit_order({.id = OrderId{10}, .owner = test_owner, .side = Side::Sell,
                                 .price = Price{18745}, .total_qty = Qty{50},
                                 .arrival_time = Timestamp{9ns},
                                 .time_in_force = TimeInForce::FOK,
                                 .self_match = SelfMatchMode::CancelNewest}),
              SubmitResult::Cancelled);
    expect_ended_before_matching();
    EXPECT_EQ(book.depth_at(Side::Buy, Price{18745}), Qty{50});
}

// ---------- The group stays with the order ----------

TEST_F(SelfMatchBook, FeedOrdersHaveNoGroup) {
    ASSERT_EQ(book.apply_add(OrderId{1}, Side::Buy, Price{18740}, Qty{30}, Timestamp{1ns}),
              ApplyAddResult::Accepted);

    EXPECT_EQ(book.find_order(OrderId{1})->self_match_group, no_self_match_group);
}

TEST_F(SelfMatchBook, SubmitStoresTheRequestsGroup) {
    ASSERT_EQ(book.submit_order(buy(Price{18740}, Qty{30}, std::nullopt, TimeInForce::GFD,
                                    SelfMatchGroup{5})),
              SubmitResult::Rested);

    EXPECT_EQ(book.find_order(OrderId{10})->self_match_group, SelfMatchGroup{5});
}

TEST_F(SelfMatchBook, AModifyThatMovesTheOrderKeepsItsGroup) {
    rest(OrderId{1}, Side::Buy, Price{18740}, Qty{30}, Timestamp{1ns});
    set_group(OrderId{1}, SelfMatchGroup{3});

    ASSERT_EQ(book.modify_order({.id = OrderId{1}, .owner = test_owner, .price = Price{18741},
                                 .total_qty = Qty{30}, .arrival_time = Timestamp{2ns}}),
              ModifyResult::LostPriority);

    EXPECT_EQ(book.find_order(OrderId{1})->self_match_group, SelfMatchGroup{3});
}

TEST_F(SelfMatchBook, AFeedModifyThatMovesTheOrderKeepsItsGroup) {
    rest(OrderId{1}, Side::Buy, Price{18740}, Qty{30}, Timestamp{1ns});
    set_group(OrderId{1}, SelfMatchGroup{3});

    ASSERT_EQ(book.apply_modify(OrderId{1}, Price{18741}, Qty{30}, Timestamp{2ns}),
              ApplyModifyResult::Modified);

    EXPECT_EQ(book.find_order(OrderId{1})->self_match_group, SelfMatchGroup{3});
}

TEST_F(SelfMatchBook, AFeedReplaceKeepsTheGroup) {
    rest(OrderId{1}, Side::Buy, Price{18740}, Qty{30}, Timestamp{1ns});
    set_group(OrderId{1}, SelfMatchGroup{3});

    ASSERT_EQ(book.apply_replace(OrderId{1}, OrderId{7}, Price{18741}, Qty{30}, Timestamp{2ns}),
              ApplyReplaceResult::Replaced);

    EXPECT_EQ(book.find_order(OrderId{7})->self_match_group, SelfMatchGroup{3});
}
