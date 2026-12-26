// Random tests: RapidCheck makes up lists of actions, and after every action the rules that must
// always hold are checked. When a list breaks a rule, RapidCheck removes and simplifies actions
// for as long as the rule still breaks, and prints the short list that is left.

#include <cstddef>
#include <map>
#include <optional>
#include <ostream>
#include <variant>
#include <vector>

#include <gtest/gtest.h>
#include <rapidcheck/gtest.h>

#include "orderbook/book/order_book.hpp"
#include "test_utils.hpp"

using namespace orderbook::book;
using namespace orderbook::core;

namespace {

// One thing a trader does. An action to cancel does not hold an order id, because no one knows
// yet which orders will rest; `pick` chooses one of those resting when its turn comes.
struct Action {
    enum class Kind { Submit, Cancel };
    Kind kind;
    Side side;
    int price;
    int qty;
    std::size_t pick;
};

// How RapidCheck prints an action when a rule breaks.
std::ostream& operator<<(std::ostream& os, const Action& action) {
    if (action.kind == Action::Kind::Cancel) return os << "cancel resting #" << action.pick;
    return os << (action.side == Side::Buy ? "buy " : "sell ") << action.qty << " @ "
              << action.price;
}

// Only ten prices, so orders often share a price and wait in a queue; with thousands of prices
// almost every order would be alone at its own. Two submits for each cancel, so the book fills up.
rc::Gen<Action> any_action() {
    return rc::gen::construct<Action>(
        rc::gen::weightedElement<Action::Kind>({{2, Action::Kind::Submit},
                                                {1, Action::Kind::Cancel}}),
        rc::gen::element(Side::Buy, Side::Sell),
        rc::gen::inRange(100, 110),
        rc::gen::inRange(1, 51),
        rc::gen::inRange<std::size_t>(0, 50));
}

std::vector<OrderRow> all_resting(const OrderBook& book) {
    BookSnapshot snapshot = book.snapshot();
    snapshot.bids.insert(snapshot.bids.end(), snapshot.asks.begin(), snapshot.asks.end());
    return snapshot.bids;
}

// The action's place in the list is the order's id and its time, so both only ever grow.
void perform(OrderBook& book, const Action& action, int number) {
    if (action.kind == Action::Kind::Submit) {
        (void)book.submit_order({.id = OrderId{number}, .owner = test_utils::test_owner,
                                 .side = action.side, .price = Price{action.price},
                                 .total_qty = Qty{action.qty},
                                 .arrival_time = Timestamp{std::chrono::seconds{number}}});
        return;
    }
    const std::vector<OrderRow> resting = all_resting(book);
    if (resting.empty()) return;   // nothing to cancel yet
    const OrderRow& order = resting[action.pick % resting.size()];
    RC_ASSERT(book.cancel_order({.id = order.id, .owner = order.owner}) ==
              CancelResult::Cancelled);
}

// Where one order's quantity went, worked out from the events alone.
struct Account {
    Qty total{0};       // what the trader asked for in all
    Qty traded{0};
    Qty cancelled{0};
};

std::map<OrderId, Account> accounts_from(const std::vector<BookEvent>& events) {
    std::map<OrderId, Account> accounts;
    for (const BookEvent& event : events) {
        if (const auto* accepted = std::get_if<OrderAccepted>(&event)) {
            accounts[accepted->id].total = accepted->total_qty;
        } else if (const auto* trade = std::get_if<Trade>(&event)) {
            // One trade uses up quantity of both orders.
            accounts[trade->maker_id].traded += trade->qty;
            accounts[trade->taker_id].traded += trade->qty;
        } else if (const auto* removed = std::get_if<OrderRemoved>(&event);
                   removed != nullptr && removed->reason == RemoveReason::Cancelled) {
            accounts[removed->id].cancelled += removed->open_qty;
        } else if (const auto* ended = std::get_if<OrderEnded>(&event)) {
            accounts[ended->id].cancelled += ended->unfilled_qty;
        }
    }
    return accounts;
}

} // namespace

RC_GTEST_PROP(BookProperties, TheBookStaysSoundAfterEveryAction, ()) {
    const auto actions = *rc::gen::container<std::vector<Action>>(any_action());

    OrderBook book;
    int number = 0;
    for (const Action& action : actions) {
        perform(book, action, ++number);
        RC_ASSERT(book.check_invariants() == std::nullopt);
        RC_ASSERT_FALSE(book.is_crossed());
    }
}

// Quantity never appears or disappears: all of an order's total was traded, was cancelled, or still
// rests in the book.
RC_GTEST_PROP(BookProperties, EveryOrdersQuantityIsAccountedFor, ()) {
    const auto actions = *rc::gen::container<std::vector<Action>>(any_action());

    test_utils::RecordingListener recorder;
    OrderBook book{recorder};
    int number = 0;
    for (const Action& action : actions) {
        perform(book, action, ++number);
        for (const auto& [id, account] : accounts_from(recorder.events)) {
            const std::optional<Order> order = book.find_order(id);
            const Qty resting = order.has_value() ? order->open_qty : Qty{0};
            RC_ASSERT(account.total == account.traded + account.cancelled + resting);
        }
    }
}
