// Random tests: RapidCheck makes up lists of actions, and after every action the rules that must
// always hold are checked. When a list breaks a rule, RapidCheck removes and simplifies actions
// for as long as the rule still breaks, and prints the short list that is left.

#include <cstddef>
#include <optional>
#include <ostream>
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

// Only ten prices, so buys and sells often meet and price levels often hold several orders. Two
// submits for each cancel, so the book fills up.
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
