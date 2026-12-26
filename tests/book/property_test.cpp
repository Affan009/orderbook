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

// How long a submitted order may live. Rest: it stays until it is cancelled. Market: it names no
// price and never rests. A modify only looks at whether this is Market.
enum class Style { Rest, Ioc, Fok, Market };

// One thing a trader does. An action to modify or cancel does not hold an order id, because no one
// knows yet which orders will rest; `pick` chooses one of those resting when its turn comes.
struct Action {
    enum class Kind { Submit, Modify, Cancel };
    Kind kind;
    Side side;
    Style style;
    int price;
    bool keep_price;    // a modify that leaves the price as it is
    int qty;
    std::size_t pick;
};

// How RapidCheck prints an action when a rule breaks.
std::ostream& operator<<(std::ostream& os, const Action& action) {
    if (action.kind == Action::Kind::Cancel) return os << "cancel resting #" << action.pick;
    if (action.kind == Action::Kind::Modify) {
        os << "modify resting #" << action.pick << " to " << action.qty;
    } else {
        os << (action.side == Side::Buy ? "buy " : "sell ") << action.qty;
    }
    if (action.style == Style::Market) return os << " at market";
    if (action.kind == Action::Kind::Modify && action.keep_price) return os << " @ same price";
    os << " @ " << action.price;
    if (action.kind == Action::Kind::Submit && action.style == Style::Ioc) os << " IOC";
    if (action.kind == Action::Kind::Submit && action.style == Style::Fok) os << " FOK";
    return os;
}

// Only ten prices, so orders often share a price and wait in a queue; with thousands of prices
// almost every order would be alone at its own. Half the actions are submits, so the book fills up.
// Half the modifies keep the price: with a random one, hardly any would keep their place in line.
rc::Gen<Action> any_action() {
    return rc::gen::construct<Action>(
        rc::gen::weightedElement<Action::Kind>({{2, Action::Kind::Submit},
                                                {1, Action::Kind::Modify},
                                                {1, Action::Kind::Cancel}}),
        rc::gen::element(Side::Buy, Side::Sell),
        rc::gen::weightedElement<Style>({{7, Style::Rest},
                                         {1, Style::Ioc},
                                         {1, Style::Fok},
                                         {1, Style::Market}}),
        rc::gen::inRange(100, 110),
        rc::gen::arbitrary<bool>(),
        rc::gen::inRange(1, 51),
        rc::gen::inRange<std::size_t>(0, 50));
}

rc::Gen<std::vector<Action>> any_actions() {
    return rc::gen::container<std::vector<Action>>(any_action());
}

// What the test itself knows about one order. Side, price, place in line and total come from the
// trader's own requests, never from the book: a book that got one wrong would otherwise be checked
// against its own mistake.
struct Account {
    Side side{Side::None};
    std::optional<Price> price;     // empty for a market order
    bool all_or_nothing{false};     // FOK
    int in_line_since{0};           // the number of the action that gave it its place in line
    Qty total{0};                   // what the trader asked for in all
    Qty traded{0};
    Qty cancelled{0};

    Qty open() const { return total - traded - cancelled; }
};

// May a taker trade at this price?
bool accepts(const Account& taker, Price price) {
    if (!taker.price.has_value()) return true;
    return taker.side == Side::Buy ? price <= *taker.price : price >= *taker.price;
}

// Price-time priority between two resting orders of one side: the better price first, then the
// one longer in line.
bool goes_before(const Account& a, const Account& b) {
    if (a.price != b.price) return a.side == Side::Buy ? *a.price > *b.price : *a.price < *b.price;
    return a.in_line_since < b.in_line_since;
}

// One book, everything done to it, and the account of every order.
class RandomRun {
public:
    RandomRun() = default;

    // The same book with its order index laid out differently, which must change nothing.
    explicit RandomRun(std::size_t index_buckets) {
        OrderBookTestAccess::orders_by_id(book_).rehash(index_buckets);
    }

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
    const std::vector<BookEvent>& events() const { return recorder_.events; }

    // Every trade so far was with the first order in line, at that order's price.
    bool traded_in_turn() const { return traded_in_turn_; }
    // Every order that gave up so far had nothing left to trade with (a FOK: not enough).
    bool gave_up_rightly() const { return gave_up_rightly_; }

private:
    void submit(const Action& action) {
        const OrderId id{number_};
        const bool is_market = (action.style == Style::Market);
        const std::optional<Price> price =
            is_market ? std::nullopt : std::optional{Price{action.price}};
        accounts_[id] = Account{.side = action.side, .price = price,
                                .all_or_nothing = (action.style == Style::Fok),
                                .in_line_since = number_, .total = Qty{action.qty}};

        TimeInForce time_in_force = TimeInForce::GTC;
        if (action.style == Style::Ioc) time_in_force = TimeInForce::IOC;
        if (action.style == Style::Fok) time_in_force = TimeInForce::FOK;
        (void)book_.submit_order({.id = id, .owner = test_utils::test_owner, .side = action.side,
                                  .order_type = is_market ? OrderType::Market : OrderType::Limit,
                                  .price = price, .total_qty = Qty{action.qty},
                                  .arrival_time = now(), .time_in_force = time_in_force});
    }

    void modify(const OrderRow& order, const Action& action) {
        Account& account = accounts_[order.id];
        const bool is_market = (action.style == Style::Market);
        std::optional<Price> price = action.keep_price ? account.price : Price{action.price};
        if (is_market) price = std::nullopt;

        const Qty old_open = account.open();
        // A trader cannot take back what already traded, so the total never goes below it.
        account.total = std::max(Qty{action.qty}, account.traded);
        // Only the same price with no more quantity keeps its place in line.
        if (price != account.price || account.open() > old_open) account.in_line_since = number_;
        account.price = price;

        (void)book_.modify_order({.id = order.id, .owner = order.owner,
                                  .order_type = is_market ? OrderType::Market : OrderType::Limit,
                                  .price = price, .total_qty = Qty{action.qty},
                                  .arrival_time = now()});
    }

    void cancel(const OrderRow& order) {
        RC_ASSERT(book_.cancel_order({.id = order.id, .owner = order.owner}) ==
                  CancelResult::Cancelled);
    }

    void read_new_events() {
        for (; events_read_ < recorder_.events.size(); ++events_read_) {
            const BookEvent& event = recorder_.events[events_read_];
            if (const auto* trade = std::get_if<Trade>(&event)) {
                if (!is_in_turn(*trade)) traded_in_turn_ = false;
                // One trade uses up quantity of both orders.
                accounts_[trade->maker_id].traded += trade->qty;
                accounts_[trade->taker_id].traded += trade->qty;
            } else if (const auto* removed = std::get_if<OrderRemoved>(&event);
                       removed != nullptr && removed->reason == RemoveReason::Cancelled) {
                accounts_[removed->id].cancelled += removed->open_qty;
            } else if (const auto* ended = std::get_if<OrderEnded>(&event)) {
                Account& account = accounts_[ended->id];
                if (ended->unfilled_qty > Qty{0} && !must_give_up(account)) {
                    gave_up_rightly_ = false;
                }
                account.cancelled += ended->unfilled_qty;
            }
        }
    }

    // Looks at the orders as they were just before the trade.
    bool is_in_turn(const Trade& trade) const {
        const Account& maker = accounts_.at(trade.maker_id);
        if (trade.price != maker.price || !accepts(accounts_.at(trade.taker_id), trade.price)) {
            return false;
        }
        for (const auto& [id, other] : accounts_) {
            if (other.side == maker.side && other.open() > Qty{0} && goes_before(other, maker)) {
                return false;
            }
        }
        return true;
    }

    // A FOK gives up when the book holds less than it wants, before trading anything. Any other
    // order gives up only when nothing is left at a price it accepts.
    bool must_give_up(const Account& taker) const {
        Qty available{0};
        for (const auto& [id, other] : accounts_) {
            if (other.side != taker.side && other.open() > Qty{0} && accepts(taker, *other.price)) {
                available += other.open();
            }
        }
        if (taker.all_or_nothing) return taker.traded == Qty{0} && available < taker.total;
        return available == Qty{0};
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
    std::size_t events_read_{0};
    bool traded_in_turn_{true};
    bool gave_up_rightly_{true};
    int number_{0};   // the action's place in the list: a new order's id, and the time
};

} // namespace

RC_GTEST_PROP(BookProperties, TheBookStaysSoundAfterEveryAction, ()) {
    const auto actions = *any_actions();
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
    const auto actions = *any_actions();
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

// Price-time priority: the best price trades first, and at one price the order longest in line.
RC_GTEST_PROP(BookProperties, TheFirstOrderInLineAlwaysTradesFirst, ()) {
    const auto actions = *any_actions();
    RandomRun run;
    for (const Action& action : actions) {
        run.perform(action);
        RC_ASSERT(run.traded_in_turn());
    }
}

// An IOC or a market order is cancelled only when nothing more can trade, and a FOK only when the
// book holds too little to fill it.
RC_GTEST_PROP(BookProperties, AnOrderGivesUpOnlyWhenItMust, ()) {
    const auto actions = *any_actions();
    RandomRun run;
    for (const Action& action : actions) {
        run.perform(action);
        RC_ASSERT(run.gave_up_rightly());
    }
}

// The same actions always give the same events and the same book, however the index of order ids
// happens to be laid out in memory.
RC_GTEST_PROP(BookProperties, TheSameActionsGiveTheSameEvents, ()) {
    const auto actions = *any_actions();
    RandomRun first;
    RandomRun second{1009};
    for (const Action& action : actions) {
        first.perform(action);
        second.perform(action);
    }
    RC_ASSERT(first.events() == second.events());
    RC_ASSERT(state_hash(first.book().snapshot()) == state_hash(second.book().snapshot()));
}
