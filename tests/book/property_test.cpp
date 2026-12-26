// Random tests: RapidCheck makes up lists of actions, and after every action a rule that must
// always hold is checked. When a list breaks a rule, RapidCheck removes and simplifies actions for
// as long as the rule still breaks, and prints the short list that is left.

#include <cstddef>
#include <optional>
#include <span>
#include <variant>

#include <gtest/gtest.h>
#include <rapidcheck/gtest.h>

#include "book_answers.hpp"
#include "event_mirror.hpp"
#include "orderbook/book/order_book.hpp"
#include "random_run.hpp"

using namespace orderbook::book;
using namespace orderbook::core;
using namespace random_run;

RC_GTEST_PROP(BookProperties, TheBookStaysSoundAfterEveryAction, ()) {
    const auto actions = *any_actions();
    RandomRun run{*any_venue()};
    for (const Action& action : actions) {
        run.perform(action);
        RC_ASSERT(run.book().check_invariants() == std::nullopt);
        RC_ASSERT_FALSE(run.book().is_crossed());
    }
}

// Quantity never appears or disappears: all of an order's total was traded, was cancelled, was
// taken off by a self-match Decrement, or still rests in the book.
RC_GTEST_PROP(BookProperties, EveryOrdersQuantityIsAccountedFor, ()) {
    const auto actions = *any_actions();
    RandomRun run{*any_venue()};
    for (const Action& action : actions) {
        run.perform(action);
        for (const auto& [id, account] : run.accounts()) {
            const std::optional<Order> order = run.book().find_order(id);
            const Qty resting = order.has_value() ? order->open_qty : Qty{0};
            RC_ASSERT(account.total == account.traded + account.cancelled +
                                       account.self_match_cut + resting);
        }
    }
}

// Every resting order is as its trader asked, in every detail the book stores and in its place in
// line: a modify or a trade changes only what it should.
RC_GTEST_PROP(BookProperties, EveryRestingOrderIsAsItsTraderAsked, ()) {
    const auto actions = *any_actions();
    RandomRun run{*any_venue()};
    for (const Action& action : actions) {
        run.perform(action);
        RC_ASSERT(run.book().snapshot() == run.expected_book());
    }
}

// Whatever you ask the book, about its prices, its levels or one order, the answer is what a plain
// count over the resting orders gives. An order that is gone has no answer.
RC_GTEST_PROP(BookProperties, TheBookAnswersRightly, ()) {
    const auto actions = *any_actions();
    RandomRun run{*any_venue()};
    for (const Action& action : actions) {
        run.perform(action);
        RC_ASSERT(test_utils::answers_rightly(run.book(), run.expected_book()));
        for (const auto& [id, account] : run.accounts()) {
            if (account.open() > Qty{0}) continue;
            RC_ASSERT_FALSE(run.book().find_order(id).has_value());
            RC_ASSERT_FALSE(run.book().queue_ahead(id).has_value());
        }
    }
}

// The best price always trades first. At one price, time priority gives everything to the order
// longest in line; pro-rata gives each order its share by size.
RC_GTEST_PROP(BookProperties, EveryTradeFollowsTheMatchRule, ()) {
    const auto actions = *any_actions();
    RandomRun run{*any_venue()};
    for (const Action& action : actions) {
        run.perform(action);
        RC_ASSERT(run.traded_by_the_rule());
    }
}

// An IOC or a market order is cancelled only when nothing more can trade, and a FOK only when the
// book holds too little to fill it.
RC_GTEST_PROP(BookProperties, AnOrderGivesUpOnlyWhenItMust, ()) {
    const auto actions = *any_actions();
    RandomRun run{*any_venue()};
    for (const Action& action : actions) {
        run.perform(action);
        RC_ASSERT(run.gave_up_rightly());
    }
}

// An order that asked not to trade with its own firm never does, and what happens instead is what
// its mode says.
RC_GTEST_PROP(BookProperties, SelfMatchPreventionDoesWhatWasAsked, ()) {
    const auto actions = *any_actions();
    RandomRun run{*any_venue()};
    for (const Action& action : actions) {
        run.perform(action);
        RC_ASSERT(run.self_match_rightly());
    }
}

// At the end of a day, exactly the orders whose time is over leave: bids first, then asks, each
// side in priority order.
RC_GTEST_PROP(BookProperties, OrdersExpireExactlyWhenTheirTimeIsOver, ()) {
    const auto actions = *any_actions();
    RandomRun run{*any_venue()};
    for (const Action& action : actions) {
        run.perform(action);
        RC_ASSERT(run.expired_rightly());
    }
}

// A request with a mistake in it is refused for that mistake, with one event, and changes nothing.
RC_GTEST_PROP(BookProperties, ARefusedRequestChangesNothing, ()) {
    const auto actions = *any_actions();
    RandomRun run{*any_venue()};
    for (const Action& action : actions) {
        run.perform(action);
        RC_ASSERT(run.refused_rightly());
    }
}

// The same actions always give the same events and the same book, however the index of order ids
// happens to be laid out in memory.
RC_GTEST_PROP(BookProperties, TheSameActionsGiveTheSameEvents, ()) {
    const auto actions = *any_actions();
    const Venue venue = *any_venue();
    RandomRun first{venue};
    RandomRun second{venue, 1009};
    for (const Action& action : actions) {
        first.perform(action);
        second.perform(action);
    }
    RC_ASSERT(first.events() == second.events());
    RC_ASSERT(state_hash(first.book().snapshot()) == state_hash(second.book().snapshot()));
}

// Events are numbered 1, 2, 3, ... with no gap and no repeat, so a listener notices a lost one.
RC_GTEST_PROP(BookProperties, EveryEventHasTheNextNumber, ()) {
    const auto actions = *any_actions();
    RandomRun run{*any_venue()};
    for (const Action& action : actions) run.perform(action);

    int expected = 1;
    for (const BookEvent& event : run.events()) {
        const SeqNum seq = std::visit([](const auto& e) { return e.seq; }, event);
        RC_ASSERT(seq == SeqNum{expected});
        expected++;
    }
}

// Trades are numbered 1, 2, 3, ... with no gap and no repeat; the other events do not count.
RC_GTEST_PROP(BookProperties, EveryTradeHasTheNextNumber, ()) {
    const auto actions = *any_actions();
    RandomRun run{*any_venue()};
    for (const Action& action : actions) run.perform(action);

    int expected = 1;
    for (const BookEvent& event : run.events()) {
        const auto* trade = std::get_if<Trade>(&event);
        if (!trade) continue;              // not a trade: skip it
        RC_ASSERT(trade->trade_id == TradeId{expected});
        expected++;
    }
}

// The events of one call tell what happened in the order it happened: accepted first, each trade
// before what it did to the resting order, and resting or ending last.
RC_GTEST_PROP(BookProperties, TheEventsOfOneCallTellTheStoryInOrder, ()) {
    const auto actions = *any_actions();
    RandomRun run{*any_venue()};
    for (const Action& action : actions) {
        const std::size_t before = run.events().size();
        run.perform(action);
        RC_ASSERT(tells_the_story(action, std::span{run.events()}.subspan(before)));
    }
}

// Every event carries the right details: accepted and modified repeat the trader's request, a trade
// names the incoming order's side, and each change names the order's own side, price and quantity.
RC_GTEST_PROP(BookProperties, EveryEventSaysWhatHappened, ()) {
    const auto actions = *any_actions();
    RandomRun run{*any_venue()};
    for (const Action& action : actions) {
        run.perform(action);
        RC_ASSERT(run.events_say_what_happened());
    }
}

// The result of a submit or a modify is what became of the order.
RC_GTEST_PROP(BookProperties, EveryCallReturnsWhatHappened, ()) {
    const auto actions = *any_actions();
    RandomRun run{*any_venue()};
    for (const Action& action : actions) {
        run.perform(action);
        RC_ASSERT(run.returned_what_happened());
    }
}

// Only the final event of a call says so, so a listener knows when the book is settled again.
RC_GTEST_PROP(BookProperties, OnlyTheFinalEventOfACallIsLast, ()) {
    const auto actions = *any_actions();
    RandomRun run{*any_venue()};
    for (const Action& action : actions) {
        const std::size_t before = run.events().size();
        run.perform(action);
        for (std::size_t i = before; i < run.events().size(); ++i) {
            const bool last = std::visit([](const auto& e) { return e.last; }, run.events()[i]);
            const bool is_final = (i + 1 == run.events().size());
            RC_ASSERT(last == is_final);
        }
    }
}

// Whoever hears only the events knows exactly what is in the book, down to the place in line.
RC_GTEST_PROP(BookProperties, AListenerCanRebuildTheBook, ()) {
    const auto actions = *any_actions();
    RandomRun run{*any_venue()};
    test_utils::EventMirror mirror;
    std::size_t read = 0;
    for (const Action& action : actions) {
        run.perform(action);
        for (; read < run.events().size(); ++read) mirror.read(run.events()[read]);
        RC_ASSERT(mirror.matches(run.book().snapshot()));
    }
}
