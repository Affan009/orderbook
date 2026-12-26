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
    // A modify or cancel always comes from the firm that owns the order, in the order's own group.
    int firm;
    int group;
    std::optional<SelfMatchMode> self_match;
};

std::ostream& print_self_match(std::ostream& os, const Action& action) {
    if (action.kind == Action::Kind::Submit) {
        os << ", firm " << action.firm;
        if (action.group != 0) os << " group " << action.group;
    }
    if (!action.self_match.has_value()) return os;
    switch (*action.self_match) {
        case SelfMatchMode::CancelNewest: return os << ", CancelNewest";
        case SelfMatchMode::CancelOldest: return os << ", CancelOldest";
        case SelfMatchMode::CancelBoth: return os << ", CancelBoth";
        case SelfMatchMode::Decrement: return os << ", Decrement";
    }
    return os;
}

// How RapidCheck prints an action when a rule breaks.
std::ostream& operator<<(std::ostream& os, const Action& action) {
    if (action.kind == Action::Kind::Cancel) return os << "cancel resting #" << action.pick;
    if (action.kind == Action::Kind::Modify) {
        os << "modify resting #" << action.pick << " to " << action.qty;
    } else {
        os << (action.side == Side::Buy ? "buy " : "sell ") << action.qty;
    }
    if (action.style == Style::Market) {
        os << " at market";
    } else if (action.kind == Action::Kind::Modify && action.keep_price) {
        os << " @ same price";
    } else {
        os << " @ " << action.price;
    }
    if (action.kind == Action::Kind::Submit && action.style == Style::Ioc) os << " IOC";
    if (action.kind == Action::Kind::Submit && action.style == Style::Fok) os << " FOK";
    return print_self_match(os, action);
}

// Only ten prices, so orders often share a price and wait in a queue; with thousands of prices
// almost every order would be alone at its own. Half the actions are submits, so the book fills up.
// Half the modifies keep the price: with a random one, hardly any would keep their place in line.
// Only two firms, so an order often meets one of its own firm's.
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
        rc::gen::inRange<std::size_t>(0, 50),
        rc::gen::inRange(1, 3),
        rc::gen::weightedElement<int>({{4, 0}, {1, 1}, {1, 2}}),
        rc::gen::weightedElement<std::optional<SelfMatchMode>>(
            {{4, std::nullopt},
             {1, SelfMatchMode::CancelNewest},
             {1, SelfMatchMode::CancelOldest},
             {1, SelfMatchMode::CancelBoth},
             {1, SelfMatchMode::Decrement}}));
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
    int firm{0};
    int group{0};                   // 0: no group
    std::optional<SelfMatchMode> self_match;   // what its last submit or modify asked for
    Qty total{0};                   // what the trader asked for in all
    Qty traded{0};
    Qty cancelled{0};
    Qty self_match_cut{0};          // taken off by a Decrement, without a trade

    Qty open() const { return total - traded - cancelled - self_match_cut; }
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

// Must these two be kept from trading, if the taker asked for that? Two groups of one firm may
// trade with each other; an order with no group counts as its firm's own against every group.
bool is_own_order(const Account& a, const Account& b) {
    return a.firm == b.firm && (a.group == 0 || b.group == 0 || a.group == b.group);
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
    // Every time an order met its own firm's so far, what its self-match mode says happened.
    bool self_match_rightly() const { return self_match_rightly_; }

private:
    void submit(const Action& action) {
        const OrderId id{number_};
        const bool is_market = (action.style == Style::Market);
        const std::optional<Price> price =
            is_market ? std::nullopt : std::optional{Price{action.price}};
        accounts_[id] = Account{.side = action.side, .price = price,
                                .all_or_nothing = (action.style == Style::Fok),
                                .in_line_since = number_, .firm = action.firm,
                                .group = action.group, .self_match = action.self_match,
                                .total = Qty{action.qty}};
        taker_id_ = id;

        TimeInForce time_in_force = TimeInForce::GTC;
        if (action.style == Style::Ioc) time_in_force = TimeInForce::IOC;
        if (action.style == Style::Fok) time_in_force = TimeInForce::FOK;
        (void)book_.submit_order({.id = id, .owner = OwnerId{action.firm}, .side = action.side,
                                  .order_type = is_market ? OrderType::Market : OrderType::Limit,
                                  .price = price, .total_qty = Qty{action.qty},
                                  .arrival_time = now(), .time_in_force = time_in_force,
                                  .self_match = action.self_match,
                                  .self_match_group = SelfMatchGroup(action.group)});
    }

    void modify(const OrderRow& order, const Action& action) {
        Account& account = accounts_[order.id];
        const bool is_market = (action.style == Style::Market);
        std::optional<Price> price = action.keep_price ? account.price : Price{action.price};
        if (is_market) price = std::nullopt;

        const Qty old_open = account.open();
        // A trader cannot take back what already traded, so the total never goes below it.
        // A new total also ends what a Decrement took off: only what traded counts against it.
        account.total = std::max(Qty{action.qty}, account.traded);
        account.self_match_cut = Qty{0};
        // Only the same price with no more quantity keeps its place in line.
        if (price != account.price || account.open() > old_open) account.in_line_since = number_;
        account.price = price;
        account.self_match = action.self_match;
        taker_id_ = order.id;

        (void)book_.modify_order({.id = order.id, .owner = order.owner,
                                  .order_type = is_market ? OrderType::Market : OrderType::Limit,
                                  .price = price, .total_qty = Qty{action.qty},
                                  .arrival_time = now(), .self_match = action.self_match});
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
                const Account& taker = accounts_[trade->taker_id];
                if (taker.self_match.has_value() &&
                    is_own_order(taker, accounts_[trade->maker_id])) {
                    self_match_rightly_ = false;
                }
                // One trade uses up quantity of both orders.
                accounts_[trade->maker_id].traded += trade->qty;
                accounts_[trade->taker_id].traded += trade->qty;
            } else if (const auto* removed = std::get_if<OrderRemoved>(&event)) {
                if (removed->reason == RemoveReason::Cancelled) {
                    accounts_[removed->id].cancelled += removed->open_qty;
                } else if (removed->reason == RemoveReason::SelfMatch) {
                    read_self_match(removed->id, removed->open_qty);
                }
            } else if (const auto* reduced = std::get_if<OrderReduced>(&event);
                       reduced != nullptr && reduced->reason == ReduceReason::SelfMatch) {
                read_self_match(reduced->id, reduced->by);
            } else if (const auto* ended = std::get_if<OrderEnded>(&event)) {
                read_ended(*ended);
            }
        }
    }

    // The book took `qty` off a resting order because the taker met its own firm's.
    void read_self_match(OrderId id, Qty qty) {
        Account& maker = accounts_[id];
        Account& taker = accounts_[taker_id_];
        const bool all_of_it = (qty == maker.open());
        const bool mode_does_this =
            taker.self_match == SelfMatchMode::Decrement
                ? qty == std::min(maker.open(), taker.open())
                : all_of_it && (taker.self_match == SelfMatchMode::CancelOldest ||
                                taker.self_match == SelfMatchMode::CancelBoth);
        if (first_for(taker) != &maker || !is_own_order(taker, maker) || !mode_does_this) {
            self_match_rightly_ = false;
        }
        if (taker.self_match == SelfMatchMode::Decrement) {
            maker.self_match_cut += qty;
            taker.self_match_cut += qty;
        } else {
            maker.cancelled += qty;
        }
        self_match_event_ = events_read_;
    }

    void read_ended(const OrderEnded& ended) {
        Account& taker = accounts_[ended.id];
        const bool stopped_by_self_match = (ended.reason == EndReason::SelfMatch);
        // A FOK that cannot trade in full gives up before it meets any order.
        if (ended.reason != EndReason::InsufficientQty &&
            stopped_by_self_match != must_stop_for_self_match(taker)) {
            self_match_rightly_ = false;
        }
        if (!stopped_by_self_match && ended.unfilled_qty > Qty{0} && !must_give_up(taker)) {
            gave_up_rightly_ = false;
        }
        taker.cancelled += ended.unfilled_qty;
    }

    // CancelNewest stops the taker in front of its own firm's order; CancelBoth right after that
    // order was cancelled; Decrement when the last cut used the taker up.
    bool must_stop_for_self_match(const Account& taker) const {
        const bool just_met_one = events_read_ > 0 && self_match_event_ == events_read_ - 1;
        if (taker.self_match == SelfMatchMode::CancelNewest) {
            const Account* first = first_for(taker);
            return taker.open() > Qty{0} && first != nullptr && is_own_order(taker, *first);
        }
        if (taker.self_match == SelfMatchMode::CancelBoth) return just_met_one;
        if (taker.self_match == SelfMatchMode::Decrement) {
            return just_met_one && taker.open() == Qty{0};
        }
        return false;
    }

    // The resting orders a taker may trade with, the first in line first.
    std::vector<const Account*> line_for(const Account& taker) const {
        std::vector<const Account*> line;
        for (const auto& [id, other] : accounts_) {
            if (other.side != taker.side && other.open() > Qty{0} && accepts(taker, *other.price)) {
                line.push_back(&other);
            }
        }
        std::ranges::sort(line, [](const Account* a, const Account* b) {
            return goes_before(*a, *b);
        });
        return line;
    }

    const Account* first_for(const Account& taker) const {
        const std::vector<const Account*> line = line_for(taker);
        return line.empty() ? nullptr : line.front();
    }

    // Looks at the orders as they were just before the trade.
    bool is_in_turn(const Trade& trade) const {
        const Account& maker = accounts_.at(trade.maker_id);
        const Account& taker = accounts_.at(trade.taker_id);
        return first_for(taker) == &maker && trade.price == maker.price;
    }

    // A FOK gives up before trading anything, when it could not trade in full. Any other order
    // gives up only when nothing is left at a price it accepts.
    bool must_give_up(const Account& taker) const {
        if (taker.all_or_nothing) return taker.traded == Qty{0} && !could_fill(taker);
        return line_for(taker).empty();
    }

    // CancelOldest clears the taker's own firm's orders out of the way; every other mode would stop
    // or shrink the taker there, so it could not trade in full.
    bool could_fill(const Account& taker) const {
        Qty available{0};
        for (const Account* maker : line_for(taker)) {
            if (available >= taker.total) return true;
            if (taker.self_match.has_value() && is_own_order(taker, *maker)) {
                if (taker.self_match != SelfMatchMode::CancelOldest) return false;
                continue;
            }
            available += maker->open();
        }
        return available >= taker.total;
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
    bool self_match_rightly_{true};
    OrderId taker_id_{no_order_id};   // the order last submitted or modified
    std::optional<std::size_t> self_match_event_;   // the last self-match cut's place in the events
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

// Quantity never appears or disappears: all of an order's total was traded, was cancelled, was
// taken off by a self-match Decrement, or still rests in the book.
RC_GTEST_PROP(BookProperties, EveryOrdersQuantityIsAccountedFor, ()) {
    const auto actions = *any_actions();
    RandomRun run;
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

// An order that asked not to trade with its own firm never does, and what happens instead is what
// its mode says.
RC_GTEST_PROP(BookProperties, SelfMatchPreventionDoesWhatWasAsked, ()) {
    const auto actions = *any_actions();
    RandomRun run;
    for (const Action& action : actions) {
        run.perform(action);
        RC_ASSERT(run.self_match_rightly());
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
