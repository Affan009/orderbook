#pragma once

// The machinery of the feed's random tests: messages RapidCheck makes up, and FeedRun, which gives
// them to a book and to a second, very simple book, so the two can be compared.

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <ostream>
#include <set>
#include <vector>

#include <rapidcheck.h>

#include "orderbook/book/order_book.hpp"
#include "scale.hpp"
#include "test_utils.hpp"

namespace feed_run {

using namespace orderbook::book;
using namespace orderbook::core;

// One message of a feed. `pick` chooses one of the resting orders when its turn comes. Some
// messages are wrong on purpose: an id the book does not know, an id it already has, no quantity,
// a quantity above the limit, or the id or the side left out.
struct Message {
    enum class Kind { Add, Cancel, Modify, Reduce, Replace, Execute, Clear };
    Kind kind;
    Side side;
    int price;
    bool keep_price;
    int qty;
    std::size_t pick;
    bool wrong_id;
    bool used_new_id;   // a replace whose new id is already in the book, perhaps the old one itself
    bool printable;
    // A new order takes the id of one that is gone, and a wrong id is that of one that is gone.
    // With none gone yet: an id never used.
    bool gone_id;
    bool no_id;     // of a replace: no new id
    bool no_side;   // only an add has one
    bool too_large;     // of a new quantity: an add, a modify or a replace
};

inline std::ostream& operator<<(std::ostream& os, const Message& message) {
    const auto resting = [&]() -> std::ostream& {
        if (message.no_id && message.kind != Message::Kind::Replace) return os << " no id";
        if (!message.wrong_id) return os << " resting #" << message.pick;
        return os << (message.gone_id ? " gone id" : " unknown id");
    };
    const auto quantity = [&]() -> std::ostream& {
        return message.too_large ? os << "too many" : os << message.qty;
    };
    const auto new_terms = [&]() -> std::ostream& {
        os << " to ";
        quantity() << " @ ";
        return message.keep_price ? os << "same price" : os << message.price;
    };
    switch (message.kind) {
        case Message::Kind::Add:
            os << (message.side == Side::Buy ? "add buy " : "add sell ");
            quantity() << " @ " << message.price;
            if (message.no_side) os << " without a side";
            if (message.no_id) return os << " without an id";
            if (message.wrong_id) return os << " with a used id";
            return message.gone_id ? os << " with a gone id" : os;
        case Message::Kind::Cancel: os << "cancel"; return resting();
        case Message::Kind::Modify: os << "modify"; resting(); return new_terms();
        case Message::Kind::Reduce: os << "reduce"; return resting() << " by " << message.qty;
        case Message::Kind::Replace:
            os << "replace"; resting(); new_terms();
            if (message.no_id) return os << " without a new id";
            if (message.used_new_id) return os << " with a used id";
            return message.gone_id ? os << " with a gone id" : os;
        case Message::Kind::Execute:
            os << "execute";
            return resting() << " for " << message.qty
                             << (message.printable ? "" : ", not printable");
        case Message::Kind::Clear: return os << "clear";
    }
    return os;
}

// A clear is `others` times rarer than usual.
inline rc::Gen<Message> any_message(std::size_t others) {
    return rc::gen::construct<Message>(
        rc::gen::weightedElement<Message::Kind>({{16 * others, Message::Kind::Add},
                                                 {4 * others, Message::Kind::Cancel},
                                                 {6 * others, Message::Kind::Modify},
                                                 {5 * others, Message::Kind::Reduce},
                                                 {4 * others, Message::Kind::Replace},
                                                 {5 * others, Message::Kind::Execute},
                                                 {1, Message::Kind::Clear}}),
        rc::gen::element(Side::Buy, Side::Sell),
        rc::gen::inRange(100, 110),
        rc::gen::arbitrary<bool>(),
        rc::gen::inRange(0, 21),
        rc::gen::inRange<std::size_t>(0, 50),
        rc::gen::weightedElement<bool>({{9, false}, {1, true}}),
        rc::gen::weightedElement<bool>({{3, false}, {1, true}}),
        rc::gen::arbitrary<bool>(),
        rc::gen::weightedElement<bool>({{3, false}, {1, true}}),
        rc::gen::weightedElement<bool>({{39, false}, {1, true}}),
        rc::gen::weightedElement<bool>({{39, false}, {1, true}}),
        rc::gen::weightedElement<bool>({{39, false}, {1, true}}));
}

// Three lists in four are short, up to a hundred messages. The others have up to eight hundred and
// are hardly ever cleared, so the book fills up.
inline rc::Gen<std::vector<Message>> any_messages() {
    return rc::gen::weightedOneOf<std::vector<Message>>(
        {{3, rc::gen::container<std::vector<Message>>(any_message(1))},
         {1, rc::gen::scale(8, rc::gen::container<std::vector<Message>>(any_message(20)))}});
}

// The simple book: one list of orders, nothing cached, nothing indexed.
class SimpleBook {
public:
    struct Resting {
        Side side;
        int in_line_since;   // the number of the message that gave it its place in line
        OrderRow row;
    };

    Resting* find(OrderId id) {
        const auto it = std::ranges::find(orders_, id, [](const Resting& r) { return r.row.id; });
        return it == orders_.end() ? nullptr : &*it;
    }

    void add(Side side, OrderId id, Price price, Qty qty, Timestamp time, int number) {
        orders_.push_back({side, number,
                           OrderRow{.id = id, .owner = no_owner, .time_in_force = TimeInForce::GTC,
                                    .expire_date = no_market_date,
                                    .self_match_group = no_self_match_group, .price = price,
                                    .open_qty = qty, .executed_qty = Qty{0},
                                    .arrival_time = time}});
    }

    void remove(OrderId id) {
        std::erase_if(orders_, [id](const Resting& r) { return r.row.id == id; });
    }

    bool holds(OrderId id) const {
        return std::ranges::any_of(orders_, [id](const Resting& r) { return r.row.id == id; });
    }

    void clear() { orders_.clear(); }
    std::size_t size() const { return orders_.size(); }
    const OrderRow& at(std::size_t i) const { return orders_[i].row; }

    BookSnapshot snapshot() const {
        std::vector<Resting> sorted = orders_;
        std::ranges::sort(sorted, [](const Resting& a, const Resting& b) {
            if (a.side != b.side) return a.side == Side::Buy;
            if (a.row.price != b.row.price) {
                return (a.side == Side::Buy) == (a.row.price > b.row.price);
            }
            return a.in_line_since < b.in_line_since;
        });
        BookSnapshot snapshot;
        for (const Resting& r : sorted) {
            (r.side == Side::Buy ? snapshot.bids : snapshot.asks).push_back(r.row);
        }
        return snapshot;
    }

private:
    std::vector<Resting> orders_;
};

// Both books, and everything the feed said to them.
class FeedRun {
public:
    explicit FeedRun(const test_utils::Scale& scale) : scale_{scale} {}

    // Gives the message to both books. False if the real one gave a wrong result.
    bool receive(const Message& message) {
        ++number_;
        events_before_ = recorder_.events.size();
        events_expected_.clear();
        // A message about an order needs one: with an empty book it names an unknown id.
        const bool known = !message.wrong_id && expected_.size() > 0;
        OrderId id = known ? expected_.at(message.pick % expected_.size()).id
                           : gone_id_or(OrderId{1'000'000}, message);
        if (message.no_id && message.kind != Message::Kind::Replace) id = no_order_id;
        if (is_gone(id)) ++late_messages_;
        switch (message.kind) {
            case Message::Kind::Add: return add(message);
            case Message::Kind::Cancel: return cancel(id);
            case Message::Kind::Modify: return modify(id, message);
            case Message::Kind::Reduce: return reduce(id, scale_.qty(message.qty));
            case Message::Kind::Replace: return replace(id, message);
            case Message::Kind::Execute: return execute(id, message);
            case Message::Kind::Clear: {
                const std::size_t count = expected_.size();
                expected_.clear();
                expect_event(BookCleared{.seq = SeqNum{0}, .last = true});
                return book_.apply_clear() == count;
            }
        }
        return false;
    }

    const OrderBook& book() const { return book_; }
    BookSnapshot expected() const { return expected_.snapshot(); }
    const std::vector<BookEvent>& events() const { return recorder_.events; }
    // How often each result came back; RejectReason can hold the result of any call.
    const std::map<RejectReason, int>& results() const { return results_; }
    // How many new orders took the id of one that was gone.
    int ids_used_again() const { return ids_used_again_; }
    // How many messages named an order that was gone.
    int late_messages() const { return late_messages_; }
    // The events the last message sent, and those it should have sent.
    std::vector<BookEvent> last_events() const {
        return {recorder_.events.begin() + static_cast<std::ptrdiff_t>(events_before_),
                recorder_.events.end()};
    }
    const std::vector<BookEvent>& events_expected() const { return events_expected_; }

private:
    template <typename Result>
    Result counted(Result result) {
        ++results_[result];
        return result;
    }

    bool is_gone(OrderId id) const { return used_ids_.contains(id) && !expected_.holds(id); }

    // The id of an order that is gone, or `other` when none is or the message does not ask for it.
    OrderId gone_id_or(OrderId other, const Message& message) const {
        std::vector<OrderId> gone;
        for (const OrderId id : used_ids_) {
            if (is_gone(id)) gone.push_back(id);
        }
        if (!message.gone_id || gone.empty()) return other;
        return gone[message.pick % gone.size()];
    }

    // The next event the message should send. Its sequence number follows the one before it.
    template <typename Event>
    void expect_event(Event event) {
        const std::size_t before = events_before_ + events_expected_.size();
        event.seq = SeqNum{static_cast<std::int64_t>(before) + 1};
        events_expected_.push_back(event);
    }

    void expect_refusal(Operation operation, OrderId id, RejectReason reason) {
        expect_event(OrderRejected{.seq = SeqNum{0}, .operation = operation, .id = id,
                                   .reason = reason, .last = true});
    }

    void expect_added(OrderId id, Side side, Price price, Qty qty) {
        expect_event(OrderAdded{.seq = SeqNum{0}, .id = id, .side = side, .price = price,
                                .open_qty = qty, .last = true});
    }

    // The order leaves as it was: at its own price, with all that was still open.
    void expect_removed(const SimpleBook::Resting& order, RemoveReason reason, bool last) {
        expect_event(OrderRemoved{.seq = SeqNum{0}, .id = order.row.id, .side = order.side,
                                  .price = order.row.price, .open_qty = order.row.open_qty,
                                  .reason = reason, .last = last});
    }

    void expect_reduced(const SimpleBook::Resting& order, Qty by, ReduceReason reason) {
        expect_event(OrderReduced{.seq = SeqNum{0}, .id = order.row.id, .side = order.side,
                                  .price = order.row.price, .open_qty = order.row.open_qty - by,
                                  .by = by, .reason = reason, .last = true});
    }

    // Puts an order in the simple book.
    void expect_order(Side side, OrderId id, Price price, Qty qty) {
        used_ids_.insert(id);
        expected_.add(side, id, price, qty, now(), number_);
        expect_added(id, side, price, qty);
    }

    bool add(const Message& message) {
        const bool used = message.wrong_id && expected_.size() > 0;
        OrderId id = used ? expected_.at(message.pick % expected_.size()).id
                          : gone_id_or(OrderId{number_}, message);
        if (message.no_id) id = no_order_id;
        const Side side = message.no_side ? Side::None : message.side;
        const Price price = scale_.price(message.price);
        const Qty qty = new_qty(message);
        // Everything that is wrong with the message: each is a right reason to refuse it.
        std::set<ApplyAddResult> wrong;
        if (id == no_order_id) wrong.insert(ApplyAddResult::InvalidOrderId);
        else if (used) wrong.insert(ApplyAddResult::DuplicateOrderId);
        if (side == Side::None) wrong.insert(ApplyAddResult::InvalidSide);
        if (qty == Qty{0}) wrong.insert(ApplyAddResult::ZeroQuantity);
        if (qty > max_order_qty) wrong.insert(ApplyAddResult::QuantityTooLarge);
        if (wrong.empty()) {
            if (is_gone(id)) ++ids_used_again_;
            expect_order(side, id, price, qty);
        }
        const ApplyAddResult actual = counted(book_.apply_add(id, side, price, qty, now()));
        if (wrong.empty()) return actual == ApplyAddResult::Accepted;
        expect_refusal(Operation::ApplyAdd, id, actual);
        return wrong.contains(actual);
    }

    bool cancel(OrderId id) {
        const SimpleBook::Resting* order = expected_.find(id);
        const bool known = (order != nullptr);
        if (known) expect_removed(*order, RemoveReason::Cancelled, true);
        else expect_refusal(Operation::ApplyCancel, id, ApplyCancelResult::UnknownOrderId);
        expected_.remove(id);
        return counted(book_.apply_cancel(id)) ==
               (known ? ApplyCancelResult::Cancelled : ApplyCancelResult::UnknownOrderId);
    }

    bool modify(OrderId id, const Message& message) {
        SimpleBook::Resting* order = expected_.find(id);
        const Price price = price_for(order, message);
        const Qty qty = new_qty(message);
        ApplyModifyResult result = ApplyModifyResult::Modified;
        if (order == nullptr) {
            result = ApplyModifyResult::UnknownOrderId;
        } else if (qty == Qty{0}) {
            result = ApplyModifyResult::ZeroQuantity;
        } else if (qty > max_order_qty) {
            result = ApplyModifyResult::QuantityTooLarge;
        } else {
            // Only the same price with no more quantity keeps its place and its time.
            if (price != order->row.price || qty > order->row.open_qty) {
                expect_removed(*order, RemoveReason::Modified, false);
                expect_added(id, order->side, price, qty);
                order->in_line_since = number_;
                order->row.arrival_time = now();
            } else if (qty < order->row.open_qty) {
                expect_reduced(*order, order->row.open_qty - qty, ReduceReason::Modified);
            }
            order->row.price = price;
            order->row.open_qty = qty;
        }
        if (result != ApplyModifyResult::Modified) {
            expect_refusal(Operation::ApplyModify, id, result);
        }
        return counted(book_.apply_modify(id, price, qty, now())) == result;
    }

    bool reduce(OrderId id, Qty by) {
        SimpleBook::Resting* order = expected_.find(id);
        ApplyReduceResult result = ApplyReduceResult::Reduced;
        if (order == nullptr) {
            result = ApplyReduceResult::UnknownOrderId;
        } else if (by == Qty{0}) {
            result = ApplyReduceResult::ZeroQuantity;
        } else if (by < order->row.open_qty) {
            expect_reduced(*order, by, ReduceReason::Reduced);
            order->row.open_qty -= by;
        } else {
            result = by == order->row.open_qty ? ApplyReduceResult::Removed
                                               : ApplyReduceResult::OverReduced;
            expect_removed(*order, RemoveReason::Reduced, true);
            expected_.remove(id);
        }
        if (events_expected_.empty()) expect_refusal(Operation::ApplyReduce, id, result);
        return counted(book_.apply_reduce(id, by)) == result;
    }

    bool replace(OrderId id, const Message& message) {
        const SimpleBook::Resting* order = expected_.find(id);
        OrderId new_id = gone_id_or(OrderId{number_}, message);
        if (message.used_new_id && expected_.size() > 0) {
            new_id = expected_.at(static_cast<std::size_t>(message.price) % expected_.size()).id;
        }
        if (message.no_id) new_id = no_order_id;
        const Price price = price_for(order, message);
        const Qty qty = new_qty(message);
        ApplyReplaceResult result = ApplyReplaceResult::Replaced;
        if (new_id == no_order_id) {
            result = ApplyReplaceResult::InvalidOrderId;
        } else if (order == nullptr) {
            result = ApplyReplaceResult::UnknownOrderId;
        } else if (qty == Qty{0}) {
            result = ApplyReplaceResult::ZeroQuantity;
        } else if (qty > max_order_qty) {
            result = ApplyReplaceResult::QuantityTooLarge;
        } else if (new_id != id && expected_.find(new_id) != nullptr) {
            result = ApplyReplaceResult::DuplicateOrderId;
        } else {
            const Side side = order->side;
            expect_removed(*order, RemoveReason::Replaced, false);
            if (is_gone(new_id)) ++ids_used_again_;
            expected_.remove(id);
            expect_order(side, new_id, price, qty);
        }
        if (events_expected_.empty()) expect_refusal(Operation::ApplyReplace, id, result);
        return counted(book_.apply_replace(id, new_id, price, qty, now())) == result;
    }

    bool execute(OrderId id, const Message& message) {
        SimpleBook::Resting* order = expected_.find(id);
        const Qty fill = scale_.qty(message.qty);
        // A feed may name another price than the order's own, for example an auction's.
        const std::optional<Price> price =
            message.keep_price ? std::nullopt : std::optional{scale_.price(message.price)};
        ApplyExecuteResult result = ApplyExecuteResult::PartiallyFilled;
        if (order == nullptr) {
            result = ApplyExecuteResult::UnknownOrderId;
        } else if (fill == Qty{0}) {
            result = ApplyExecuteResult::ZeroQuantity;
        } else {
            const Qty filled = std::min(fill, order->row.open_qty);
            if (message.printable) {
                expect_event(
                    Trade{.seq = SeqNum{0}, .trade_id = TradeId{number_}, .maker_id = id,
                          .taker_id = no_order_id, .price = price.value_or(order->row.price),
                          .qty = filled,
                          .aggressor = order->side == Side::Buy ? Side::Sell : Side::Buy,
                          .last = false});
            }
            if (fill < order->row.open_qty) {
                expect_reduced(*order, fill, ReduceReason::Filled);
                order->row.open_qty -= fill;
                order->row.executed_qty += fill;
            } else {
                result = fill == order->row.open_qty ? ApplyExecuteResult::Filled
                                                     : ApplyExecuteResult::Overfilled;
                expect_removed(*order, RemoveReason::Filled, true);
                expected_.remove(id);
            }
        }
        if (events_expected_.empty()) expect_refusal(Operation::ApplyExecute, id, result);
        return counted(book_.apply_execute(id, fill, TradeId{number_}, price,
                                           message.printable)) == result;
    }

    Qty new_qty(const Message& message) const {
        return message.too_large ? max_order_qty + Qty{1} : scale_.qty(message.qty);
    }

    Price price_for(const SimpleBook::Resting* order, const Message& message) const {
        if (message.keep_price && order != nullptr) return order->row.price;
        return scale_.price(message.price);
    }

    Timestamp now() const { return test_utils::time_of(number_); }

    test_utils::Scale scale_;
    test_utils::RecordingListener recorder_;
    OrderBook book_{recorder_};
    SimpleBook expected_;
    std::set<OrderId> used_ids_;   // of every order that ever rested
    std::map<RejectReason, int> results_;
    int ids_used_again_{0};
    int late_messages_{0};
    std::size_t events_before_{0};
    std::vector<BookEvent> events_expected_;
    int number_{0};   // the message's place in the list: usually a new order's id, and its time
};

} // namespace feed_run
