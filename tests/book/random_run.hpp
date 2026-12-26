#pragma once

// The machinery of the random tests in property_test.cpp: the actions RapidCheck makes up, and
// RandomRun, which performs them on a book and keeps its own account of every order.

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <ostream>
#include <span>
#include <utility>
#include <variant>
#include <vector>

#include <rapidcheck.h>

#include "orderbook/book/order_book.hpp"
#include "test_utils.hpp"

namespace random_run {

using namespace orderbook::book;
using namespace orderbook::core;

// 128-bit integer (a GCC extension): two large numbers multiplied or added can pass 64 bits.
__extension__ typedef __int128 Int128;

// How long a submitted order may live: the first three may rest. Market: it names no price and
// never rests. A modify only looks at whether this is Market.
enum class Style { Gtc, Gfd, Gtd, Ioc, Fok, Market };

// Requests with one thing wrong, which the book must refuse.
enum class Mistake {
    DuplicateId, NoId, NoOwner, NoSide, NoQuantity, LimitWithoutPrice, MarketWithPrice,
    GtdWithoutDate, GtdWithImpossibleDate, DateWithoutGtd,
    ModifyUnknownOrder, ModifyOtherFirmsOrder, ModifyToNoQuantity, ModifyWithoutOwner,
    ModifyLimitWithoutPrice, ModifyMarketWithPrice,
    CancelUnknownOrder, CancelOtherFirmsOrder, CancelWithoutOwner, Count
};

inline const char* name_of(Mistake mistake) {
    constexpr const char* names[] = {
        "duplicate id", "no id", "no owner", "no side", "no quantity", "limit without price",
        "market with price", "GTD without date", "GTD with impossible date", "date without GTD",
        "modify unknown order", "modify other firm's order", "modify to no quantity",
        "modify without owner", "modify limit without price", "modify market with price",
        "cancel unknown order", "cancel other firm's order", "cancel without owner"
    };
    static_assert(std::size(names) == static_cast<std::size_t>(Mistake::Count));
    return names[static_cast<std::size_t>(mistake)];
}

// One thing that happens to the book: a trader's request, the end of a trading day, or a clear. An
// action to modify or cancel does not hold an order id, because no one knows yet which orders will
// rest; `pick` chooses one of those resting when its turn comes.
struct Action {
    enum class Kind { Submit, Modify, Cancel, EndOfDay, Clear, Mistake };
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
    int days;           // a GTD order's days after today
    Mistake mistake;
    // A new order takes the id of one that is gone, and a request about an unknown order names one
    // that is gone, as when a cancel comes too late. With none gone yet: an id never used.
    bool gone_id;
};

inline const char* name_of(SelfMatchMode mode) {
    switch (mode) {
        case SelfMatchMode::CancelNewest: return " CancelNewest";
        case SelfMatchMode::CancelOldest: return " CancelOldest";
        case SelfMatchMode::CancelBoth: return " CancelBoth";
        case SelfMatchMode::Decrement: return " Decrement";
    }
    return " ?";
}

inline std::ostream& print_self_match(std::ostream& os, const Action& action) {
    if (action.kind == Action::Kind::Submit) {
        os << ", firm " << action.firm;
        if (action.group != 0) os << " group " << action.group;
    }
    if (action.self_match.has_value()) os << ',' << name_of(*action.self_match);
    return os;
}

// How RapidCheck prints an action when a rule breaks.
inline std::ostream& operator<<(std::ostream& os, const Action& action) {
    if (action.kind == Action::Kind::Cancel) return os << "cancel resting #" << action.pick;
    if (action.kind == Action::Kind::EndOfDay) return os << "end of day";
    if (action.kind == Action::Kind::Clear) return os << "clear";
    if (action.kind == Action::Kind::Mistake) {
        return os << "mistake (" << name_of(action.mistake) << "), "
                  << (action.gone_id ? "gone #" : "resting #") << action.pick;
    }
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
    if (action.kind == Action::Kind::Submit) {
        if (action.style == Style::Gfd) os << " GFD";
        if (action.style == Style::Gtd) os << " GTD +" << action.days;
        if (action.style == Style::Ioc) os << " IOC";
        if (action.style == Style::Fok) os << " FOK";
        if (action.gone_id) os << " with the id of gone #" << action.pick;
    }
    return print_self_match(os, action);
}

// Only ten prices, so orders often share a price and wait in a queue; with thousands of prices
// almost every order would be alone at its own. Half the actions are submits, so the book fills up.
// Half the modifies keep the price: with a random one, hardly any would keep their place in line.
// Only two firms, so an order often meets one of its own firm's.
inline rc::Gen<Action> any_action() {
    return rc::gen::construct<Action>(
        rc::gen::weightedElement<Action::Kind>({{20, Action::Kind::Submit},
                                                {9, Action::Kind::Modify},
                                                {6, Action::Kind::Cancel},
                                                {2, Action::Kind::EndOfDay},
                                                {1, Action::Kind::Clear},
                                                {2, Action::Kind::Mistake}}),
        rc::gen::element(Side::Buy, Side::Sell),
        rc::gen::weightedElement<Style>({{3, Style::Gtc},
                                         {2, Style::Gfd},
                                         {2, Style::Gtd},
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
             {1, SelfMatchMode::Decrement}}),
        rc::gen::inRange(0, 4),
        rc::gen::map(rc::gen::inRange(0, static_cast<int>(Mistake::Count)),
                     [](int number) { return static_cast<Mistake>(number); }),
        rc::gen::weightedElement<bool>({{3, false}, {1, true}}));
}

// For a book that fills up: seven times in eight, a buy is priced below every sell, and the end of
// a day or a clear is rare. Twenty prices, so there are many levels too.
inline rc::Gen<Action> filling_action() {
    return rc::gen::apply(
        [](Action action, int price, int may_cross, int keep_the_book) {
            if (may_cross != 0) price = price / 2 + (action.side == Side::Buy ? 0 : 10);
            action.price = 100 + price;
            const bool empties_the_book =
                action.kind == Action::Kind::EndOfDay || action.kind == Action::Kind::Clear;
            if (empties_the_book && keep_the_book != 0) action.kind = Action::Kind::Submit;
            return action;
        },
        any_action(), rc::gen::inRange(0, 20), rc::gen::inRange(0, 8), rc::gen::inRange(0, 10));
}

// Three lists in four are short, up to a hundred actions, and their books stay almost empty. The
// others have up to eight hundred, for long queues and orders that trade many times in one call.
inline rc::Gen<std::vector<Action>> any_actions() {
    return rc::gen::weightedOneOf<std::vector<Action>>(
        {{3, rc::gen::container<std::vector<Action>>(any_action())},
         {1, rc::gen::scale(8, rc::gen::container<std::vector<Action>>(filling_action()))}});
}

// Added to every price of a list of actions, which are 100 to 119: usually nothing; or it moves
// them around zero, or up or down to the last price there is.
enum class PriceShift : std::int64_t {
    None = 0,
    AroundZero = -105,
    ToHighest = std::numeric_limits<std::int64_t>::max() - 119,
    ToLowest = std::numeric_limits<std::int64_t>::min()   // price() leaves out the 100
};

// The settings of the book a list of actions runs on, and how large its prices and quantities are.
struct Venue {
    MatchRule match_rule;
    int pro_rata_minimum;
    std::optional<std::int64_t> protection_band;   // the largest one reaches past the last price
    std::optional<SelfMatchMode> self_match_default;
    PriceShift shift;
    // Every quantity is multiplied by this. The large one leaves room to add up a thousand orders.
    std::int64_t lot;

    Price price(int in_list) const {
        const int from = (shift == PriceShift::ToLowest) ? in_list - 100 : in_list;
        return Price{static_cast<std::int64_t>(shift) + from};
    }
    Qty qty(int in_list) const { return Qty{in_list * lot}; }

    BookConfig config() const {
        BookConfig config{.self_match_default = self_match_default, .match_rule = match_rule,
                          .pro_rata_minimum = Qty{pro_rata_minimum}};
        if (protection_band.has_value()) config.protection_band = PriceDelta{*protection_band};
        return config;
    }
};

inline std::ostream& operator<<(std::ostream& os, const Venue& venue) {
    if (venue.match_rule == MatchRule::Fifo) os << "time priority";
    else os << "pro-rata, minimum " << venue.pro_rata_minimum;
    if (venue.protection_band.has_value()) os << ", band " << *venue.protection_band;
    if (venue.self_match_default.has_value()) {
        os << ", default" << name_of(*venue.self_match_default);
    }
    if (venue.shift == PriceShift::AroundZero) os << ", prices around zero (100 is -5)";
    if (venue.shift == PriceShift::ToHighest) os << ", highest prices (119 is the last)";
    if (venue.shift == PriceShift::ToLowest) os << ", lowest prices (100 is the last)";
    if (venue.lot != 1) os << ", quantities times " << venue.lot;
    return os;
}

inline rc::Gen<Venue> any_venue() {
    return rc::gen::construct<Venue>(
        rc::gen::element(MatchRule::Fifo, MatchRule::ProRata),
        rc::gen::element(1, 2, 4, 10),
        rc::gen::weightedElement<std::optional<std::int64_t>>(
            {{4, std::nullopt},
             {2, 0},
             {2, 1},
             {2, 3},
             {1, std::numeric_limits<std::int64_t>::max()}}),
        rc::gen::weightedElement<std::optional<SelfMatchMode>>(
            {{6, std::nullopt},
             {1, SelfMatchMode::CancelNewest},
             {1, SelfMatchMode::CancelOldest},
             {1, SelfMatchMode::CancelBoth},
             {1, SelfMatchMode::Decrement}}),
        rc::gen::weightedElement<PriceShift>({{5, PriceShift::None},
                                              {1, PriceShift::AroundZero},
                                              {1, PriceShift::ToHighest},
                                              {1, PriceShift::ToLowest}}),
        rc::gen::weightedElement<std::int64_t>({{3, 1}, {1, 99'999'999'999'989}}));
}

// What the test itself knows about one order. Side, price, place in line and total come from the
// trader's own requests, never from the book: a book that got one wrong would otherwise be checked
// against its own mistake.
struct Account {
    Side side{Side::None};
    // A market order's is its protection limit, or empty with none.
    std::optional<Price> price;
    bool is_market{false};
    bool all_or_nothing{false};     // FOK
    TimeInForce time_in_force{TimeInForce::GTC};
    std::optional<int> last_day{};  // the last day it may rest; empty: until it is cancelled
    int in_line_since{0};           // the number of the action that gave it its place in line
    int firm{0};
    int group{0};                   // 0: no group
    std::optional<SelfMatchMode> self_match;   // its own last request's, or else the venue's
    Qty total{0};                   // what the trader asked for in all
    Qty traded{0};
    Qty cancelled{0};               // also: expired, or cleared with the whole book
    Qty self_match_cut{0};          // taken off by a Decrement, without a trade
    bool used_up_by_cut{false};     // as a taker, a Decrement took the last of it

    Qty open() const { return total - traded - cancelled - self_match_cut; }
};

// May a taker trade at this price?
inline bool accepts(const Account& taker, Price price) {
    if (!taker.price.has_value()) return true;
    return taker.side == Side::Buy ? price <= *taker.price : price >= *taker.price;
}

// Price-time priority between two resting orders of one side: the better price first, then the
// one longer in line.
inline bool goes_before(const Account& a, const Account& b) {
    if (a.price != b.price) return a.side == Side::Buy ? *a.price > *b.price : *a.price < *b.price;
    return a.in_line_since < b.in_line_since;
}

// Must these two be kept from trading, if the taker asked for that? Two groups of one firm may
// trade with each other; an order with no group counts as its firm's own against every group.
inline bool is_own_order(const Account& a, const Account& b) {
    return a.firm == b.firm && (a.group == 0 || b.group == 0 || a.group == b.group);
}

// One book, everything done to it, and the account of every order.
class RandomRun {
public:
    explicit RandomRun(const Venue& venue) : venue_{venue}, book_{recorder_, venue.config()} {}

    // The same book with its order index laid out differently, which must change nothing.
    RandomRun(const Venue& venue, std::size_t index_buckets) : RandomRun{venue} {
        OrderBookTestAccess::orders_by_id(book_).rehash(index_buckets);
    }

    void perform(const Action& action) {
        ++number_;
        const std::vector<OrderRow> resting = all_resting();
        const OrderRow* order = resting.empty() ? nullptr : &resting[action.pick % resting.size()];
        switch (action.kind) {
            case Action::Kind::Submit: submit(action); break;
            case Action::Kind::Modify: if (order != nullptr) modify(*order, action); break;
            case Action::Kind::Cancel: if (order != nullptr) cancel(*order); break;
            case Action::Kind::EndOfDay: end_of_day(); break;
            case Action::Kind::Clear: clear(); break;
            case Action::Kind::Mistake: make_mistake(action, order); break;
        }
        read_new_events();
        // Pro-rata: every order that was due a share got it.
        if (!shares_due_.empty()) traded_by_the_rule_ = false;
        shares_due_.clear();
    }

    const OrderBook& book() const { return book_; }
    const std::map<OrderId, Account>& accounts() const { return accounts_; }
    const std::vector<BookEvent>& events() const { return recorder_.events; }
    // How often each result came back; RejectReason can hold the result of any call.
    const std::map<RejectReason, int>& results() const { return results_; }
    // How many new orders took the id of one that was gone.
    int ids_used_again() const { return ids_used_again_; }
    // How many requests named an order that was gone.
    int late_requests() const { return late_requests_; }

    // The book as the trader's requests and the trades so far say it must be.
    BookSnapshot expected_book() const {
        BookSnapshot expected;
        for (const auto& [id, account] : resting_in_order(Side::Buy)) {
            expected.bids.push_back(row_for(id, *account));
        }
        for (const auto& [id, account] : resting_in_order(Side::Sell)) {
            expected.asks.push_back(row_for(id, *account));
        }
        return expected;
    }

    // Every trade so far was at the best price, with the orders and sizes the venue's rule names.
    bool traded_by_the_rule() const { return traded_by_the_rule_; }
    // Every order that gave up so far had nothing left to trade with (a FOK: not enough).
    bool gave_up_rightly() const { return gave_up_rightly_; }
    // Every time an order met its own firm's so far, what its self-match mode says happened.
    bool self_match_rightly() const { return self_match_rightly_; }
    // Every end of day so far removed the orders whose time was over, in book order, and no others.
    bool expired_rightly() const { return expired_rightly_; }
    // Every request with a mistake so far was refused for that mistake and changed nothing.
    bool refused_rightly() const { return refused_rightly_; }
    // Every event so far named the right side, price, quantity and request.
    bool events_say_what_happened() const { return events_say_what_happened_; }
    // Every submit and modify so far returned what became of the order.
    bool returned_what_happened() const { return returned_what_happened_; }

private:
    // The id of an order that is gone, or a new one when none is or the action does not ask for it.
    OrderId gone_or_new_id(const Action& action) const {
        std::vector<OrderId> gone;
        for (const auto& [id, account] : accounts_) {
            if (account.open() == Qty{0}) gone.push_back(id);
        }
        if (!action.gone_id || gone.empty()) return OrderId{number_};
        return gone[action.pick % gone.size()];
    }

    void submit(const Action& action) {
        const OrderId id = gone_or_new_id(action);
        if (accounts_.contains(id)) ++ids_used_again_;
        const bool is_market = (action.style == Style::Market);
        TimeInForce time_in_force = TimeInForce::GFD;
        if (action.style == Style::Gtc) time_in_force = TimeInForce::GTC;
        if (action.style == Style::Gtd) time_in_force = TimeInForce::GTD;
        if (action.style == Style::Ioc) time_in_force = TimeInForce::IOC;
        if (action.style == Style::Fok) time_in_force = TimeInForce::FOK;
        const std::optional<Price> price =
            is_market ? std::nullopt : std::optional{venue_.price(action.price)};
        accounts_[id] = Account{.side = action.side,
                                .price = is_market ? protection_limit(action.side) : price,
                                .is_market = is_market,
                                .all_or_nothing = (action.style == Style::Fok),
                                .time_in_force = time_in_force,
                                .last_day = last_day(action),
                                .in_line_since = number_, .firm = action.firm,
                                .group = action.group,
                                .self_match = mode_for(action),
                                .total = venue_.qty(action.qty)};
        taker_id_ = id;

        const MarketDate expire_date =
            action.style == Style::Gtd ? date_of(today_ + action.days) : no_market_date;
        const OrderType order_type = is_market ? OrderType::Market : OrderType::Limit;
        accepted_due_ = OrderAccepted{.seq = SeqNum{0}, .id = id, .price = price,
                                      .total_qty = venue_.qty(action.qty), .arrival_time = now(),
                                      .side = action.side, .order_type = order_type,
                                      .time_in_force = time_in_force, .last = false,
                                      .expire_date = expire_date};
        const SubmitResult result = book_.submit_order(
            {.id = id, .owner = OwnerId{action.firm}, .side = action.side,
             .order_type = order_type, .price = price, .total_qty = venue_.qty(action.qty),
             .arrival_time = now(), .time_in_force = time_in_force, .expire_date = expire_date,
             .self_match = action.self_match, .self_match_group = SelfMatchGroup(action.group)});
        ++results_[result];
        read_new_events();
        if (result != submit_result(accounts_[id])) returned_what_happened_ = false;
    }

    // What became of a new order. A Decrement lowers what the order wants, so an order that trades
    // all the rest is filled.
    static SubmitResult submit_result(const Account& account) {
        if (account.open() > Qty{0}) {
            return account.traded > Qty{0} ? SubmitResult::PartiallyFilled : SubmitResult::Rested;
        }
        const bool stopped = account.cancelled > Qty{0} || account.used_up_by_cut;
        return stopped ? SubmitResult::Cancelled : SubmitResult::Filled;
    }

    void modify(const OrderRow& order, const Action& action) {
        Account& account = accounts_[order.id];
        const bool is_market = (action.style == Style::Market);
        std::optional<Price> price = action.keep_price ? account.price : venue_.price(action.price);
        if (is_market) price = std::nullopt;

        const Account old = account;
        // A trader cannot take back what already traded, so the total never goes below it.
        // A new total also ends what a Decrement took off: only what traded counts against it.
        account.total = std::max(venue_.qty(action.qty), account.traded);
        account.self_match_cut = Qty{0};
        // Only the same price with no more quantity keeps its place in line.
        if (price != account.price || account.open() > old.open()) account.in_line_since = number_;
        account.price = is_market ? protection_limit(account.side) : price;
        account.is_market = is_market;
        account.self_match = mode_for(action);
        taker_id_ = order.id;

        const Account wanted = account;
        const OrderType order_type = is_market ? OrderType::Market : OrderType::Limit;
        price_before_modify_ = old.price;
        modified_due_ = OrderModified{.seq = SeqNum{0}, .id = order.id, .price = price,
                                      .open_qty = wanted.open(), .arrival_time = now(),
                                      .side = account.side, .order_type = order_type,
                                      .last = false};
        const ModifyResult result = book_.modify_order(
            {.id = order.id, .owner = order.owner, .order_type = order_type, .price = price,
             .total_qty = venue_.qty(action.qty), .arrival_time = now(),
             .self_match = action.self_match});
        ++results_[result];
        read_new_events();
        if (result != modify_result(old, wanted, account)) returned_what_happened_ = false;
    }

    // What became of a modified order: as it was, as the trader wanted it, and as it is now.
    static ModifyResult modify_result(const Account& old, const Account& wanted,
                                      const Account& now) {
        if (wanted.open() == Qty{0}) return ModifyResult::Cancelled;
        if (wanted.in_line_since == old.in_line_since) {
            return wanted.open() == old.open() ? ModifyResult::Unchanged
                                               : ModifyResult::KeptPriority;
        }
        if (now.open() > Qty{0}) {
            return now.traded > old.traded ? ModifyResult::PartiallyFilled
                                           : ModifyResult::LostPriority;
        }
        const bool stopped = now.cancelled > Qty{0} || now.used_up_by_cut;
        return stopped ? ModifyResult::Cancelled : ModifyResult::Filled;
    }

    void cancel(const OrderRow& order) {
        const CancelResult result = book_.cancel_order({.id = order.id, .owner = order.owner});
        ++results_[result];
        RC_ASSERT(result == CancelResult::Cancelled);
    }

    std::optional<SelfMatchMode> mode_for(const Action& action) const {
        return action.self_match.has_value() ? action.self_match : venue_.self_match_default;
    }

    // How far a market order may trade: the band past the best opposite price when it arrives, but
    // no further than the last price there is.
    std::optional<Price> protection_limit(Side taker_side) const {
        const Side other_side = (taker_side == Side::Buy) ? Side::Sell : Side::Buy;
        const auto resting = resting_in_order(other_side);
        if (!venue_.protection_band.has_value() || resting.empty()) return std::nullopt;
        const Int128 best = resting.front().second->price->value();
        const Int128 band = *venue_.protection_band;
        const Int128 limit = std::clamp<Int128>(taker_side == Side::Buy ? best + band : best - band,
                                                std::numeric_limits<std::int64_t>::min(),
                                                std::numeric_limits<std::int64_t>::max());
        return Price{static_cast<std::int64_t>(limit)};
    }

    void end_of_day() {
        ++today_;
        std::vector<OrderId> expected;
        for (const Side side : {Side::Buy, Side::Sell}) {
            for (const auto& [id, account] : resting_in_order(side)) {
                if (account->last_day.has_value() && *account->last_day < today_) {
                    expected.push_back(id);
                }
            }
        }

        const std::size_t before = recorder_.events.size();
        const std::size_t count = book_.expire_orders(date_of(today_));

        std::vector<OrderId> expired;
        for (std::size_t i = before; i < recorder_.events.size(); ++i) {
            const auto* removed = std::get_if<OrderRemoved>(&recorder_.events[i]);
            if (removed == nullptr || removed->reason != RemoveReason::Expired) {
                expired_rightly_ = false;
                continue;
            }
            expired.push_back(removed->id);
        }
        if (expired != expected || count != expected.size()) expired_rightly_ = false;
    }

    void clear() {
        const std::size_t count = resting_in_order(Side::Buy).size() +
                                  resting_in_order(Side::Sell).size();
        RC_ASSERT(book_.apply_clear() == count);
    }

    // Sends a request that is right except for one thing. Some mistakes need a resting order.
    void make_mistake(const Action& action, const OrderRow* resting) {
        OrderRequest submit{.id = OrderId{number_}, .owner = OwnerId{1}, .side = Side::Buy,
                            .price = Price{105}, .total_qty = Qty{10}, .arrival_time = now()};
        ModifyRequest modify{.id = OrderId{number_}, .owner = OwnerId{1}, .price = Price{105},
                             .total_qty = Qty{10}, .arrival_time = now()};
        CancelRequest cancel{.id = OrderId{number_}, .owner = OwnerId{1}};
        if (resting != nullptr) {
            modify.id = cancel.id = resting->id;
            modify.owner = cancel.owner = resting->owner;
        }

        const BookSnapshot before = book_.snapshot();
        const std::size_t events_before = recorder_.events.size();
        const auto refuse_submit = [&](SubmitResult reason) {
            expect_refusal(book_.submit_order(submit), reason, Operation::Submit, submit.id, before,
                           events_before);
        };
        const auto refuse_modify = [&](ModifyResult reason) {
            expect_refusal(book_.modify_order(modify), reason, Operation::Modify, modify.id, before,
                           events_before);
        };
        const auto refuse_cancel = [&](CancelResult reason) {
            expect_refusal(book_.cancel_order(cancel), reason, Operation::Cancel, cancel.id, before,
                           events_before);
        };

        // An order that is gone is as unknown as one that never was, also to its own firm.
        const OrderId unknown = gone_or_new_id(action);
        const auto gone = accounts_.find(unknown);
        const OwnerId its_owner{gone == accounts_.end() ? 1 : gone->second.firm};

        switch (action.mistake) {
            case Mistake::DuplicateId:
                if (resting == nullptr) return;
                submit.id = resting->id;
                return refuse_submit(SubmitResult::DuplicateOrderId);
            case Mistake::NoId:
                submit.id = no_order_id;
                return refuse_submit(SubmitResult::InvalidOrderId);
            case Mistake::NoOwner:
                submit.owner = no_owner;
                return refuse_submit(SubmitResult::InvalidOwnerId);
            case Mistake::NoSide:
                submit.side = Side::None;
                return refuse_submit(SubmitResult::InvalidSide);
            case Mistake::NoQuantity:
                submit.total_qty = Qty{0};
                return refuse_submit(SubmitResult::ZeroQuantity);
            case Mistake::LimitWithoutPrice:
                submit.price = std::nullopt;
                return refuse_submit(SubmitResult::MissingPrice);
            case Mistake::MarketWithPrice:
                submit.order_type = OrderType::Market;
                return refuse_submit(SubmitResult::MarketWithPrice);
            case Mistake::GtdWithoutDate:
                submit.time_in_force = TimeInForce::GTD;
                return refuse_submit(SubmitResult::MissingExpireDate);
            case Mistake::GtdWithImpossibleDate:
                submit.time_in_force = TimeInForce::GTD;
                submit.expire_date = std::chrono::year{2027} / 2 / 30;
                return refuse_submit(SubmitResult::InvalidExpireDate);
            case Mistake::DateWithoutGtd:
                submit.expire_date = date_of(today_);
                return refuse_submit(SubmitResult::DateWithoutGtd);
            case Mistake::ModifyUnknownOrder:
                modify.id = unknown;
                modify.owner = its_owner;
                if (gone != accounts_.end()) ++late_requests_;
                return refuse_modify(ModifyResult::UnknownOrderId);
            case Mistake::ModifyOtherFirmsOrder:
                if (resting == nullptr) return;
                modify.owner = OwnerId{99};
                return refuse_modify(ModifyResult::UnknownOrderId);
            case Mistake::ModifyToNoQuantity:
                if (resting == nullptr) return;
                modify.total_qty = Qty{0};
                return refuse_modify(ModifyResult::ZeroQuantity);
            case Mistake::ModifyWithoutOwner:
                modify.owner = no_owner;
                return refuse_modify(ModifyResult::InvalidOwnerId);
            case Mistake::ModifyLimitWithoutPrice:
                if (resting == nullptr) return;
                modify.price = std::nullopt;
                return refuse_modify(ModifyResult::MissingPrice);
            case Mistake::ModifyMarketWithPrice:
                if (resting == nullptr) return;
                modify.order_type = OrderType::Market;
                return refuse_modify(ModifyResult::MarketWithPrice);
            case Mistake::CancelUnknownOrder:
                cancel.id = unknown;
                cancel.owner = its_owner;
                if (gone != accounts_.end()) ++late_requests_;
                return refuse_cancel(CancelResult::UnknownOrderId);
            case Mistake::CancelOtherFirmsOrder:
                if (resting == nullptr) return;
                cancel.owner = OwnerId{99};
                return refuse_cancel(CancelResult::UnknownOrderId);
            case Mistake::CancelWithoutOwner:
                cancel.owner = no_owner;
                return refuse_cancel(CancelResult::InvalidOwnerId);
            case Mistake::Count: return;
        }
    }

    // A refused request sends exactly one event, which names the request and the reason, and
    // changes nothing.
    template <typename Result>
    void expect_refusal(Result result, Result reason, Operation operation, OrderId id,
                        const BookSnapshot& before, std::size_t events_before) {
        ++results_[result];
        const auto* rejected = std::get_if<OrderRejected>(&recorder_.events.back());
        const bool one_event = (recorder_.events.size() == events_before + 1);
        if (result != reason || !one_event || rejected == nullptr ||
            rejected->reason != RejectReason{reason} || rejected->operation != operation ||
            rejected->id != id || !(book_.snapshot() == before)) {
            refused_rightly_ = false;
        }
    }

    // The orders the test believes are resting on one side, the first in line first.
    std::vector<std::pair<OrderId, const Account*>> resting_in_order(Side side) const {
        std::vector<std::pair<OrderId, const Account*>> resting;
        for (const auto& [id, account] : accounts_) {
            if (account.side == side && account.open() > Qty{0}) resting.emplace_back(id, &account);
        }
        std::ranges::sort(resting, [](const auto& a, const auto& b) {
            return goes_before(*a.second, *b.second);
        });
        return resting;
    }

    // An order gets a new arrival time exactly when it gets a new place in line.
    static OrderRow row_for(OrderId id, const Account& account) {
        const bool has_date = (account.time_in_force == TimeInForce::GTD);
        return OrderRow{.id = id, .owner = OwnerId{account.firm},
                        .time_in_force = account.time_in_force,
                        .expire_date = has_date ? date_of(*account.last_day) : no_market_date,
                        .self_match_group = SelfMatchGroup(account.group),
                        .price = *account.price, .open_qty = account.open(),
                        .executed_qty = account.traded,
                        .arrival_time = time_of(account.in_line_since)};
    }

    // Days are counted from 0, the day the run starts.
    static MarketDate date_of(int day) {
        return std::chrono::sys_days{std::chrono::year{2027} / 3 / 1} + std::chrono::days{day};
    }

    std::optional<int> last_day(const Action& action) const {
        if (action.style == Style::Gfd) return today_;
        if (action.style == Style::Gtd) return today_ + action.days;
        return std::nullopt;
    }

    void read_new_events() {
        for (; events_read_ < recorder_.events.size(); ++events_read_) {
            const BookEvent& event = recorder_.events[events_read_];
            if (const auto* trade = std::get_if<Trade>(&event)) {
                if (!follows_the_rule(*trade)) traded_by_the_rule_ = false;
                const Account& taker = accounts_[trade->taker_id];
                if (taker.self_match.has_value() &&
                    is_own_order(taker, accounts_[trade->maker_id])) {
                    self_match_rightly_ = false;
                }
                // One trade uses up quantity of both orders.
                accounts_[trade->maker_id].traded += trade->qty;
                accounts_[trade->taker_id].traded += trade->qty;
            } else if (const auto* removed = std::get_if<OrderRemoved>(&event)) {
                if (removed->reason == RemoveReason::Cancelled ||
                    removed->reason == RemoveReason::Expired) {
                    accounts_[removed->id].cancelled += removed->open_qty;
                } else if (removed->reason == RemoveReason::SelfMatch) {
                    read_self_match(removed->id, removed->open_qty);
                }
            } else if (const auto* reduced = std::get_if<OrderReduced>(&event);
                       reduced != nullptr && reduced->reason == ReduceReason::SelfMatch) {
                read_self_match(reduced->id, reduced->by);
            } else if (const auto* ended = std::get_if<OrderEnded>(&event)) {
                read_ended(*ended);
            } else if (std::holds_alternative<BookCleared>(event)) {
                for (auto& [id, account] : accounts_) account.cancelled += account.open();
            }
            if (!says_what_happened(event)) events_say_what_happened_ = false;
        }
        // A request that was taken always says so.
        if (accepted_due_.has_value() || modified_due_.has_value()) {
            events_say_what_happened_ = false;
        }
    }

    // Compares an event with the accounts, which already hold what it did. The other quantities are
    // covered by the rule that every order's quantity is accounted for.
    bool says_what_happened(const BookEvent& event) {
        if (const auto* accepted = std::get_if<OrderAccepted>(&event)) {
            return repeats_the_request(*accepted, accepted_due_);
        }
        if (const auto* modified = std::get_if<OrderModified>(&event)) {
            return repeats_the_request(*modified, modified_due_);
        }
        if (const auto* trade = std::get_if<Trade>(&event)) {
            return trade->taker_id == taker_id_ && trade->aggressor == accounts_[taker_id_].side;
        }
        if (const auto* added = std::get_if<OrderAdded>(&event)) {
            const Account& account = accounts_[added->id];
            return added->side == account.side && added->price == account.price &&
                   added->open_qty == account.open();
        }
        if (const auto* reduced = std::get_if<OrderReduced>(&event)) {
            const Account& account = accounts_[reduced->id];
            return reduced->side == account.side && reduced->price == account.price &&
                   reduced->open_qty == account.open();
        }
        if (const auto* removed = std::get_if<OrderRemoved>(&event)) {
            const Account& account = accounts_[removed->id];
            // A modify takes the order from its old price; the account already has the new one.
            const bool by_modify = (removed->reason == RemoveReason::Modified);
            return removed->side == account.side &&
                   removed->price == (by_modify ? price_before_modify_ : account.price);
        }
        return true;
    }

    // Is this the event that was due, field for field? `seq` and `last` have their own rules.
    template <typename Event>
    static bool repeats_the_request(const Event& event, std::optional<Event>& due) {
        if (!due.has_value()) return false;
        Event expected = *due;
        expected.seq = event.seq;
        expected.last = event.last;
        due.reset();
        return event == expected;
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
                                (taker.self_match == SelfMatchMode::CancelBoth &&
                                 !just_met_own_order()));   // it stops at the first one
        if (own_order_in_the_way(taker) != &maker || !mode_does_this || !shares_due_.empty()) {
            self_match_rightly_ = false;
        }
        if (taker.self_match == SelfMatchMode::Decrement) {
            maker.self_match_cut += qty;
            taker.self_match_cut += qty;
            taker.used_up_by_cut = (taker.open() == Qty{0});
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
        const bool gives_up = (ended.unfilled_qty > Qty{0});
        const EndReason reason = gives_up ? reason_to_give_up(taker) : EndReason::Filled;
        if (!stopped_by_self_match &&
            (ended.reason != reason || (gives_up && !must_give_up(taker)))) {
            gave_up_rightly_ = false;
        }
        taker.cancelled += ended.unfilled_qty;
    }

    // Was the event before this one a self-match?
    bool just_met_own_order() const {
        return events_read_ > 0 && self_match_event_ == events_read_ - 1;
    }

    // CancelNewest stops the taker in front of its own firm's order; CancelBoth right after that
    // order was cancelled; Decrement when the last cut used the taker up.
    bool must_stop_for_self_match(const Account& taker) const {
        if (taker.self_match == SelfMatchMode::CancelNewest) {
            return taker.open() > Qty{0} && own_order_in_the_way(taker) != nullptr;
        }
        if (taker.self_match == SelfMatchMode::CancelBoth) return just_met_own_order();
        if (taker.self_match == SelfMatchMode::Decrement) {
            return just_met_own_order() && taker.open() == Qty{0};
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

    // The part of a line at its best price.
    static std::vector<const Account*> best_level(const std::vector<const Account*>& line) {
        std::vector<const Account*> level;
        for (const Account* maker : line) {
            if (maker->price == line.front()->price) level.push_back(maker);
        }
        return level;
    }

    // The taker's own firm's order that it meets now, or nullptr. Under time priority it meets
    // only the first in line; under pro-rata the whole best price at once, oldest first.
    const Account* own_order_in_the_way(const Account& taker) const {
        const std::vector<const Account*> line = line_for(taker);
        if (line.empty()) return nullptr;
        if (venue_.match_rule == MatchRule::Fifo) {
            return is_own_order(taker, *line.front()) ? line.front() : nullptr;
        }
        for (const Account* maker : best_level(line)) {
            if (is_own_order(taker, *maker)) return maker;
        }
        return nullptr;
    }

    // What one order gets when a price is shared, and which order it is.
    struct Share {
        const Account* maker;
        Qty qty;
    };

    // Pro-rata: how the best price is shared, oldest first, without those that get nothing. Each
    // gets its part of the incoming quantity, rounded down, or nothing below the minimum; what is
    // left over goes to the oldest.
    std::vector<Share> shares_for(const Account& taker) const {
        const std::vector<const Account*> level = best_level(line_for(taker));
        Qty waiting{0};
        for (const Account* maker : level) waiting += maker->open();
        const Qty incoming = std::min(taker.open(), waiting);

        std::vector<Share> shares;
        Qty left = incoming;
        for (const Account* maker : level) {
            const Int128 product = Int128{maker->open().value()} * incoming.value();
            Qty qty{static_cast<std::int64_t>(product / waiting.value())};
            if (incoming < waiting && qty < Qty{venue_.pro_rata_minimum}) qty = Qty{0};
            left -= qty;
            shares.push_back({maker, qty});
        }
        for (Share& share : shares) {
            const Qty extra = std::min(left, share.maker->open() - share.qty);
            share.qty += extra;
            left -= extra;
        }
        std::erase_if(shares, [](const Share& share) { return share.qty == Qty{0}; });
        return shares;
    }

    // Looks at the orders as they were just before the trade. Under pro-rata, the first trade at a
    // price fixes what every order there is due.
    bool follows_the_rule(const Trade& trade) {
        const Account& maker = accounts_.at(trade.maker_id);
        const Account& taker = accounts_.at(trade.taker_id);
        if (trade.price != maker.price) return false;

        if (venue_.match_rule == MatchRule::Fifo) {
            const std::vector<const Account*> line = line_for(taker);
            return !line.empty() && line.front() == &maker &&
                   trade.qty == std::min(taker.open(), maker.open());
        }
        if (shares_due_.empty()) {
            if (line_for(taker).empty()) return false;
            for (const Share& share : shares_for(taker)) shares_due_.push_back(share);
        }
        const Share due = shares_due_.front();
        shares_due_.erase(shares_due_.begin());
        return due.maker == &maker && due.qty == trade.qty;
    }

    // A FOK gives up before trading anything, when it could not trade in full. Any other order
    // gives up only when nothing is left at a price it accepts.
    bool must_give_up(const Account& taker) const {
        if (taker.all_or_nothing) return taker.traded == Qty{0} && !could_fill(taker);
        return line_for(taker).empty();
    }

    // A market order that leaves orders behind was stopped by its protection limit.
    EndReason reason_to_give_up(const Account& taker) const {
        if (taker.all_or_nothing) return EndReason::InsufficientQty;
        const Side other_side = (taker.side == Side::Buy) ? Side::Sell : Side::Buy;
        const bool orders_left = !resting_in_order(other_side).empty();
        return taker.is_market && orders_left ? EndReason::ProtectionLimit : EndReason::NoLiquidity;
    }

    // CancelOldest clears the taker's own firm's orders out of the way. Every other mode would stop
    // or shrink the taker there, so it could not trade in full: under time priority when it gets to
    // that order, under pro-rata as soon as it gets to that price.
    bool could_fill(const Account& taker) const {
        std::vector<const Account*> line = line_for(taker);
        Qty available{0};
        while (!line.empty()) {
            const std::vector<const Account*> met_together =
                venue_.match_rule == MatchRule::Fifo ? std::vector{line.front()} : best_level(line);
            line.erase(line.begin(), line.begin() + std::ssize(met_together));
            for (const Account* maker : met_together) {
                const bool is_own = taker.self_match.has_value() && is_own_order(taker, *maker);
                if (is_own && taker.self_match != SelfMatchMode::CancelOldest) return false;
                if (!is_own) available += maker->open();
            }
            if (available >= taker.total) return true;
        }
        return false;
    }

    std::vector<OrderRow> all_resting() const {
        BookSnapshot snapshot = book_.snapshot();
        snapshot.bids.insert(snapshot.bids.end(), snapshot.asks.begin(), snapshot.asks.end());
        return snapshot.bids;
    }

    // Three actions in a row share one time: the book must go by the order they came in.
    static Timestamp time_of(int number) { return Timestamp{std::chrono::seconds{number / 3}}; }
    Timestamp now() const { return time_of(number_); }

    Venue venue_;
    test_utils::RecordingListener recorder_;
    OrderBook book_;
    std::map<OrderId, Account> accounts_;
    std::map<RejectReason, int> results_;
    int ids_used_again_{0};
    int late_requests_{0};
    std::size_t events_read_{0};
    std::vector<Share> shares_due_;   // pro-rata: what the price being shared still owes
    bool traded_by_the_rule_{true};
    bool gave_up_rightly_{true};
    bool self_match_rightly_{true};
    bool expired_rightly_{true};
    bool refused_rightly_{true};
    bool events_say_what_happened_{true};
    bool returned_what_happened_{true};
    std::optional<OrderAccepted> accepted_due_;   // what the next one must say; empty once it came
    std::optional<OrderModified> modified_due_;
    std::optional<Price> price_before_modify_;
    OrderId taker_id_{no_order_id};   // the order last submitted or modified
    std::optional<std::size_t> self_match_event_;   // the last self-match cut's place in the events
    int number_{0};   // the action's place in the list: usually a new order's id, and its time
    int today_{0};
};

// Reads the events of one call from the first to the last, and says whether they tell what happened
// in the right order.
class EventStory {
public:
    explicit EventStory(std::span<const BookEvent> events) : events_{events} {}

    // Accepted; then what happened to each resting order it met; then it rests or ends.
    bool is_submit() {
        const auto* accepted = next<OrderAccepted>();
        return accepted != nullptr && meets_resting_orders() && rests_or_ends(accepted->id);
    }

    // Modified; then nothing if nothing changed, or a smaller size in its place, or the order
    // leaves. If it wants more than already traded, it comes back like a new order.
    bool is_modify() {
        const auto* modified = next<OrderModified>();
        if (modified == nullptr) return false;
        if (at_end()) return true;
        if (const auto* reduced = next<OrderReduced>()) {
            return reduced->id == modified->id && reduced->reason == ReduceReason::Modified &&
                   at_end();
        }
        const auto* removed = next<OrderRemoved>();
        if (removed == nullptr || removed->id != modified->id ||
            removed->reason != RemoveReason::Modified) {
            return false;
        }
        if (modified->open_qty == Qty{0}) return at_end();
        return meets_resting_orders() && rests_or_ends(modified->id);
    }

    bool is_cancel() {
        const auto* removed = next<OrderRemoved>();
        return removed != nullptr && removed->reason == RemoveReason::Cancelled && at_end();
    }

    bool is_end_of_day() {
        while (!at_end()) {
            const auto* removed = next<OrderRemoved>();
            if (removed == nullptr || removed->reason != RemoveReason::Expired) return false;
        }
        return true;
    }

    bool is_clear() { return next<BookCleared>() != nullptr && at_end(); }
    bool is_refusal() { return next<OrderRejected>() != nullptr && at_end(); }

private:
    bool at_end() const { return events_.empty(); }

    // The next event if it is a T, and steps past it; nullptr, without a step, if it is not.
    template <typename T>
    const T* next() {
        if (events_.empty()) return nullptr;
        const T* event = std::get_if<T>(&events_.front());
        if (event != nullptr) events_ = events_.subspan(1);
        return event;
    }

    // Any number of meetings. A trade is followed at once by what it did to the resting order; a
    // self-match has no trade.
    bool meets_resting_orders() {
        while (true) {
            if (const auto* trade = next<Trade>()) {
                if (const auto* reduced = next<OrderReduced>()) {
                    if (reduced->id != trade->maker_id || reduced->by != trade->qty ||
                        reduced->reason != ReduceReason::Filled) {
                        return false;
                    }
                } else if (const auto* removed = next<OrderRemoved>()) {
                    if (removed->id != trade->maker_id || removed->open_qty != trade->qty ||
                        removed->reason != RemoveReason::Filled) {
                        return false;
                    }
                } else {
                    return false;
                }
            } else if (const auto* reduced = next<OrderReduced>()) {
                if (reduced->reason != ReduceReason::SelfMatch) return false;
            } else if (const auto* removed = next<OrderRemoved>()) {
                if (removed->reason != RemoveReason::SelfMatch) return false;
            } else {
                return true;
            }
        }
    }

    bool rests_or_ends(OrderId id) {
        if (const auto* added = next<OrderAdded>()) return added->id == id && at_end();
        const auto* ended = next<OrderEnded>();
        return ended != nullptr && ended->id == id && at_end();
    }

    std::span<const BookEvent> events_;
};

// An action that needs a resting order does nothing, and sends nothing, while the book is empty.
inline bool tells_the_story(const Action& action, std::span<const BookEvent> events) {
    if (events.empty()) return action.kind != Action::Kind::Submit;
    EventStory story{events};
    switch (action.kind) {
        case Action::Kind::Submit: return story.is_submit();
        case Action::Kind::Modify: return story.is_modify();
        case Action::Kind::Cancel: return story.is_cancel();
        case Action::Kind::EndOfDay: return story.is_end_of_day();
        case Action::Kind::Clear: return story.is_clear();
        case Action::Kind::Mistake: return story.is_refusal();
    }
    return false;
}

} // namespace random_run
