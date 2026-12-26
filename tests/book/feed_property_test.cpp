// Random tests of the feed's calls. A feed reports what already happened at its exchange, so these
// calls never trade, and the book may be crossed for a while.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <variant>
#include <vector>

#include <gtest/gtest.h>
#include <rapidcheck/gtest.h>

#include "book_answers.hpp"
#include "event_mirror.hpp"
#include "feed_run.hpp"
#include "orderbook/book/order_book.hpp"

using namespace orderbook::book;
using namespace orderbook::core;
using namespace feed_run;

// After every message the book holds exactly what a very simple second book holds: every field of
// every order, in the same order. A message with a mistake is refused and changes nothing.
RC_GTEST_PROP(FeedProperties, TheBookHoldsExactlyWhatTheFeedSaid, ()) {
    const auto messages = *any_messages();
    FeedRun run{*test_utils::any_scale()};
    for (const Message& message : messages) {
        RC_ASSERT(run.receive(message));
        RC_ASSERT(run.book().snapshot() == run.expected());
        RC_ASSERT(run.book().check_invariants() == std::nullopt);
    }
}

// The answers to every question about the book are right, also while the feed leaves it crossed.
RC_GTEST_PROP(FeedProperties, TheBookAnswersRightly, ()) {
    const auto messages = *any_messages();
    FeedRun run{*test_utils::any_scale()};
    for (const Message& message : messages) {
        run.receive(message);
        RC_ASSERT(test_utils::answers_rightly(run.book(), run.expected()));
    }
}

// Every message sends exactly the events that tell what it did, and a message that changes nothing
// sends none. So a trade is sent when the feed reports a printable execution, and never otherwise.
RC_GTEST_PROP(FeedProperties, EveryEventSaysWhatHappened, ()) {
    const auto messages = *any_messages();
    FeedRun run{*test_utils::any_scale()};
    for (const Message& message : messages) {
        run.receive(message);
        RC_ASSERT(run.last_events() == run.events_expected());
    }
}

// Whoever hears only the events knows exactly what is in the book, number by number.
RC_GTEST_PROP(FeedProperties, AListenerCanRebuildTheBook, ()) {
    const auto messages = *any_messages();
    FeedRun run{*test_utils::any_scale()};
    test_utils::EventMirror mirror;
    std::size_t read = 0;
    for (const Message& message : messages) {
        run.receive(message);
        for (; read < run.events().size(); ++read) {
            const BookEvent& event = run.events()[read];
            mirror.read(event);
            const bool is_final = (read + 1 == run.events().size());
            RC_ASSERT(std::visit([](const auto& e) { return e.seq; }, event) ==
                      SeqNum{static_cast<std::int64_t>(read) + 1});
            RC_ASSERT(std::visit([](const auto& e) { return e.last; }, event) == is_final);
        }
        RC_ASSERT(mirror.matches(run.book().snapshot()));
    }
}
