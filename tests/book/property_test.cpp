// Random tests: RapidCheck makes up lists of actions, and after every action the rules that must
// always hold are checked. When a list breaks a rule, RapidCheck removes and simplifies actions
// for as long as the rule still breaks, and prints the short list that is left.

#include <algorithm>
#include <chrono>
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

// One thing a trader does. An action to modify or cancel does not hold an order id, because no one
// knows yet which orders will rest; `pick` chooses one of those resting when its turn comes.
struct Action {
    enum class Kind { Submit, Modify, Cancel };
    Kind kind;
    Side side;
    int price;
    int qty;
    std::size_t pick;
};

// How RapidCheck prints an action when a rule breaks.
std::ostream& operator<<(std::ostream& os, const Action& action) {
    if (action.kind == Action::Kind::Cancel) return os << "cancel resting #" << action.pick;
    if (action.kind == Action::Kind::Modify) {
        return os << "modify resting #" << action.pick << " to " << action.qty << " @ "
                  << action.price;
    }
    return os << (action.side == Side::Buy ? "buy " : "sell ") << action.qty << " @ "
              << action.price;
}

// Only ten prices, so orders often share a price and wait in a queue; with thousands of prices
// almost every order would be alone at its own. Half the actions are submits, so the book fills up.
rc::Gen<Action> any_action() {
    return rc::gen::construct<Action>(
        rc::gen::weightedElement<Action::Kind>({{2, Action::Kind::Submit},
                                                {1, Action::Kind::Modify},
                                                {1, Action::Kind::Cancel}}),
        rc::gen::element(Side::Buy, Side::Sell),
        rc::gen::inRange(100, 110),
        rc::gen::inRange(1, 51),
        rc::gen::inRange<std::size_t>(0, 50));
}

// Where one order's quantity went. The total comes from the trader's own requests, never from the
// book: a book that got it wrong would otherwise be checked against its own mistake.
struct Account {
    Qty total{0};       // what the trader asked for in all
    Qty traded{0};
    Qty cancelled{0};
};

// One book, everything done to it, and the account of every order.
class RandomRun {
public:
    void perform(const Action& action) {
        ++number_;
        if (action.kind == Action::Kind::Submit) {
            submit(action);
        } else if (const std::vector<OrderRow> resting = all_resting(); !resting.empty()) {
            const OrderRow& order = resting[action.pick % resting.size()];
            if (action.kind == Action::Kind::Modify) modify(order, action);
            else cancel(order);
        }
        read_new_events();
    }

    const OrderBook& book() const { return book_; }
    const std::map<OrderId, Account>& accounts() const { return accounts_; }

private:
    void submit(const Action& action) {
        const OrderId id{number_};
        accounts_[id].total = Qty{action.qty};
        (void)book_.submit_order({.id = id, .owner = test_utils::test_owner, .side = action.side,
                                  .price = Price{action.price}, .total_qty = Qty{action.qty},
                                  .arrival_time = now()});
    }

    void modify(const OrderRow& order, const Action& action) {
        Account& account = accounts_[order.id];
        // A trader cannot take back what already traded, so the total never goes below it.
        account.total = std::max(Qty{action.qty}, account.traded);
        (void)book_.modify_order({.id = order.id, .owner = order.owner,
                                  .price = Price{action.price}, .total_qty = Qty{action.qty},
                                  .arrival_time = now()});
    }

    void cancel(const OrderRow& order) {
        RC_ASSERT(book_.cancel_order({.id = order.id, .owner = order.owner}) ==
                  CancelResult::Cancelled);
    }

    void read_new_events() {
        for (const BookEvent& event : recorder_.events) {
            if (const auto* trade = std::get_if<Trade>(&event)) {
                // One trade uses up quantity of both orders.
                accounts_[trade->maker_id].traded += trade->qty;
                accounts_[trade->taker_id].traded += trade->qty;
            } else if (const auto* removed = std::get_if<OrderRemoved>(&event);
                       removed != nullptr && removed->reason == RemoveReason::Cancelled) {
                accounts_[removed->id].cancelled += removed->open_qty;
            } else if (const auto* ended = std::get_if<OrderEnded>(&event)) {
                accounts_[ended->id].cancelled += ended->unfilled_qty;
            }
        }
        recorder_.events.clear();
    }

    std::vector<OrderRow> all_resting() const {
        BookSnapshot snapshot = book_.snapshot();
        snapshot.bids.insert(snapshot.bids.end(), snapshot.asks.begin(), snapshot.asks.end());
        return snapshot.bids;
    }

    Timestamp now() const { return Timestamp{std::chrono::seconds{number_}}; }

    test_utils::RecordingListener recorder_;
    OrderBook book_{recorder_};
    std::map<OrderId, Account> accounts_;
    int number_{0};   // the action's place in the list: a new order's id, and the time
};

} // namespace

RC_GTEST_PROP(BookProperties, TheBookStaysSoundAfterEveryAction, ()) {
    const auto actions = *rc::gen::container<std::vector<Action>>(any_action());

    RandomRun run;
    for (const Action& action : actions) {
        run.perform(action);
        RC_ASSERT(run.book().check_invariants() == std::nullopt);
        RC_ASSERT_FALSE(run.book().is_crossed());
    }
}

// Quantity never appears or disappears: all of an order's total was traded, was cancelled, or still
// rests in the book.
RC_GTEST_PROP(BookProperties, EveryOrdersQuantityIsAccountedFor, ()) {
    const auto actions = *rc::gen::container<std::vector<Action>>(any_action());

    RandomRun run;
    for (const Action& action : actions) {
        run.perform(action);
        for (const auto& [id, account] : run.accounts()) {
            const std::optional<Order> order = run.book().find_order(id);
            const Qty resting = order.has_value() ? order->open_qty : Qty{0};
            RC_ASSERT(account.total == account.traded + account.cancelled + resting);
        }
    }
}
