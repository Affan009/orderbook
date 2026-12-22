#pragma once

#include <cstdint>
#include <cstddef>
#include <functional>
#include <iosfwd>
#include <map>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

#include "orderbook/book/level.hpp"
#include "orderbook/book/listener.hpp"
#include "orderbook/book/order.hpp"
#include "orderbook/book/pro_rata.hpp"
#include "orderbook/book/results.hpp"
#include "orderbook/book/snapshot.hpp"
#include "orderbook/core/types.hpp"

namespace orderbook::book {

// Tells which rule check_invariants() found broken first.
enum class InvariantViolation : std::uint8_t {
    EmptyLevel, NonPositiveQty, WrongSide, WrongPrice,
    IndexMismatch, DepthMismatch, CountMismatch,
    WrongTimeInForce, WrongExpireDate
};

// What a trader asks submit_order for: the order before it meets the book.
struct OrderRequest {
    core::OrderId id;
    core::OwnerId owner;
    core::Side side;
    OrderType order_type{OrderType::Limit};
    std::optional<core::Price> price;   // a limit order's price; empty for a market order
    core::Qty total_qty;
    core::Timestamp arrival_time;
    TimeInForce time_in_force{TimeInForce::GFD};
    core::MarketDate expire_date{core::no_market_date};
    std::optional<SelfMatchMode> self_match{};   // empty: the book's default applies
    SelfMatchGroup self_match_group{no_self_match_group};
};

// What a trader asks cancel_order for: which order, and which firm is asking.
struct CancelRequest {
    core::OrderId id;
    core::OwnerId owner;
};

// What a trader asks modify_order for: the order's new terms; the side stays as it rests.
struct ModifyRequest {
    core::OrderId id;
    core::OwnerId owner;
    OrderType order_type{OrderType::Limit};
    std::optional<core::Price> price;
    core::Qty total_qty;
    core::Timestamp arrival_time;
    std::optional<SelfMatchMode> self_match{};   // empty: the book's default applies
};

// How a price level shares a taker among its orders: Fifo gives it to the oldest first (time
// priority); ProRata shares it by open quantity (see share_pro_rata).
enum class MatchRule : std::uint8_t { Fifo, ProRata };

// Settings fixed when the book is built, chosen by whoever runs the venue.
// protection_band: how far past the best opposite price a market order may trade; empty means
// no limit.
// self_match_default: the self-match mode for requests that name none; empty means such orders
// may trade with their own firm's.
// match_rule: how each price level shares a taker; time priority unless the venue chooses pro-rata.
// pro_rata_minimum: under pro-rata, the smallest share an order is given; a smaller one becomes 0
// (0 and 1 mean the same).
struct BookConfig {
    std::optional<core::PriceDelta> protection_band{};
    std::optional<SelfMatchMode> self_match_default{};
    MatchRule match_rule{MatchRule::Fifo};
    core::Qty pro_rata_minimum{1};
};

// One price level as seen from outside the book: a copy of its price, depth and number of
// orders, taken when top_levels is called.
struct DepthLevel {
    core::Price price;
    core::Qty qty;
    std::size_t order_count;

    bool operator==(const DepthLevel&) const = default;
};

// Orderbook structure that collects and sorts bids and asks according to price level.
class OrderBook {
public:
    OrderBook();
    explicit OrderBook(OrderBookListener& listener, BookConfig config = {});

    OrderBook(const OrderBook&) = delete;
    OrderBook& operator=(const OrderBook&) = delete;

    OrderBook(OrderBook&&) = default;
    OrderBook& operator=(OrderBook&&) = default;

    // Trader calls: requests that may trade.
    [[nodiscard]] SubmitResult submit_order(const OrderRequest& request);
    [[nodiscard]] CancelResult cancel_order(const CancelRequest& request);
    [[nodiscard]] ModifyResult modify_order(const ModifyRequest& request);

    // Venue call: the exchange's end-of-day routine, never a trader's request.
    // Removes every resting GFD order and every GTD order dated before next_trading_date, in
    // book order (bids then asks, best price first, oldest first); returns how many it removed.
    [[nodiscard]] std::size_t expire_orders(core::MarketDate next_trading_date);

    // Feed calls: copy what a feed reported; these never trade.
    [[nodiscard]] ApplyAddResult apply_add(
        core::OrderId id,
        core::Side side,
        core::Price price,
        core::Qty open_qty,
        core::Timestamp arrival_time
    );
    [[nodiscard]] ApplyCancelResult apply_cancel(core::OrderId id);
    [[nodiscard]] ApplyModifyResult apply_modify(
        core::OrderId id,
        core::Price new_price,
        core::Qty new_open_qty,
        core::Timestamp time
    );
    [[nodiscard]] ApplyReduceResult apply_reduce(core::OrderId id, core::Qty by);
    [[nodiscard]] ApplyReplaceResult apply_replace(
        core::OrderId old_id,
        core::OrderId new_id,
        core::Price new_price,
        core::Qty new_open_qty,
        core::Timestamp time
    );
    [[nodiscard]] ApplyExecuteResult apply_execute(
        core::OrderId id,
        core::Qty fill_qty,
        core::TradeId trade_id,
        std::optional<core::Price> price,
        bool printable
    );
    // Empties the book when a feed says "start again"; returns how many orders it removed.
    // seq and trade ids keep running.
    [[nodiscard]] std::size_t apply_clear();

    [[nodiscard]] bool is_crossed() const;

    std::optional<Order> find_order(core::OrderId id) const;
    // How much rests ahead of the order in its level's queue. Under time priority that is what
    // must trade before it; under pro-rata it is only its place, used for leftovers.
    std::optional<core::Qty> queue_ahead(core::OrderId id) const;
    std::optional<core::Price> best_bid() const;
    std::optional<core::Price> best_ask() const;
    core::Qty depth_at(core::Side side, core::Price price) const;
    // Writes the best levels of one side into the caller's buffer, best price first, and returns
    // the rows it wrote. Writes at most out.size() rows; rows after those are left untouched.
    [[nodiscard]] std::span<const DepthLevel> top_levels(
        core::Side side, std::span<DepthLevel> out
    ) const;
    // Copies every resting order, to compare two books or save one. It allocates memory and walks
    // the whole book, so it is not for the matching path.
    [[nodiscard]] BookSnapshot snapshot() const;
    void print_book(std::ostream& out) const;
    [[nodiscard]] std::optional<InvariantViolation> check_invariants() const;

private:
    friend struct OrderBookTestAccess;

    // Storage changes only; these never send events. Every public function goes through them.
    // Puts an order at the back of its price level's queue and indexes it.
    void insert_resting(const Order& order);

    // Takes an order out of its level and the index, erasing the level if it empties.
    // Returns the removed order.
    Order remove_resting(Level::iterator order_it);

    // Shrinks a resting order by `by` (less than its quantity); it keeps its place.
    // Returns the order after the cut.
    Order reduce_resting(Level::iterator order_it, core::Qty by);

    // Part of the order trades: adds `filled_qty` to its executed_qty, then cuts its open
    // quantity by it; it keeps its place. Returns the order after the cut.
    Order partial_fill_resting(Level::iterator order_it, core::Qty filled_qty);

    // Used by matching; `side` is the resting side. A copy of the front order of that side's best
    // level, or nothing if the side is empty.
    std::optional<Order> best_front(core::Side side) const;

    // How one matching run ended: the quantity the taker has left, the quantity it traded (a
    // Decrement lowers the first without adding to the second), and whether a self-match stopped
    // it (CancelNewest, CancelBoth, or a Decrement that used the taker up), in which case the
    // caller ends the taker with what is left.
    struct MatchOutcome {
        core::Qty remaining_qty;
        core::Qty traded_qty;
        bool self_match_stop;
    };

    // Trades `qty` for order `id` against the other side, best price first and, within a level,
    // as the book's match_rule says (step_fifo or step_pro_rata), until it is filled, the next
    // price is beyond `limit` (no limit: until the side is empty), or a self-match under `mode`
    // stops it. A resting order is the taker's own when is_self_match says so for `owner` and
    // `group`.
    MatchOutcome match_orders(
        core::OrderId id,
        core::Side side,
        std::optional<core::Price> limit,
        core::Qty qty,
        core::OwnerId owner,
        SelfMatchGroup group,
        std::optional<SelfMatchMode> mode
    );

    // One pass of match_orders under time priority, against the front order of the other side:
    // handles a self-match with it under `mode`, or trades `qty` against it. Returns only what
    // this pass did: what the taker has left, what it traded now, and whether a self-match
    // stopped it. match_orders replaces its remaining quantity, adds the traded one, and stops.
    MatchOutcome step_fifo(
        const Order& maker,
        core::OrderId id,
        core::Side side,
        core::Qty qty,
        core::OwnerId owner,
        SelfMatchGroup group,
        std::optional<SelfMatchMode> mode
    );

    // One pass of match_orders under pro-rata, against the whole best level of the other side.
    // With a mode and an own order at the level, applies the mode and returns without trading;
    // match_orders then calls again for what is left (the level may be gone). Otherwise shares
    // `qty` among the level's orders (share_pro_rata) and trades each share, oldest first.
    MatchOutcome step_pro_rata(
        core::OrderId id,
        core::Side side,
        core::Qty qty,
        core::OwnerId owner,
        SelfMatchGroup group,
        std::optional<SelfMatchMode> mode
    );

    // One trade against one resting order: sends the Trade at the order's price, then removes the
    // order if `fill` uses it up, or partly fills it (it keeps its place), sending OrderRemoved or
    // OrderReduced. `fill` must be above zero and no more than its open quantity. If the order was
    // removed, `maker_it` is invalid afterwards.
    void trade_resting(
        Level::iterator maker_it,
        core::Qty fill,
        core::OrderId taker_id,
        core::Side taker_side
    );

    // A self-match takes out a resting order with no trade: removes it whole and sends
    // OrderRemoved (SelfMatch). `order_it` is invalid afterwards.
    void remove_self_match(Level::iterator order_it);

    // A self-match cuts a resting order by `by` (less than its open quantity) with no trade, so
    // its executed_qty is unchanged and it keeps its place. Sends OrderReduced (SelfMatch).
    void reduce_self_match(Level::iterator order_it, core::Qty by);

    // Reads only: whether the taker could trade all of `needed` at prices equal to or better than
    // `limit`. A FOK uses it before any trade, so it must predict match_orders. Without a mode,
    // level totals are enough. With one, the firm's own orders are skipped under CancelOldest;
    // under the other modes the count stops at the first own order under time priority, and
    // counts nothing at that level under pro-rata (nobody there would trade).
    bool can_fill(
        core::Side side, std::optional<core::Price> limit, core::Qty needed,
        core::OwnerId owner, SelfMatchGroup group, std::optional<SelfMatchMode> mode
    ) const;

    // The mode one request runs under: its own, else the book's default, else none.
    std::optional<SelfMatchMode> self_match_mode(
        std::optional<SelfMatchMode> requested
    ) const;

    // Whether the resting order counts as the taker's own: the same owner and, when both name a
    // group, the same group.
    static bool is_self_match(
        const Order& resting,
        core::OwnerId taker_owner,
        SelfMatchGroup taker_group
    );

    // The furthest price a market order from `taker_side` may trade at: the best opposite price
    // plus the band for a buy, minus it for a sell, clamped at the largest or smallest Price.
    // Empty when the book has no band or the other side is empty.
    std::optional<core::Price> protection_limit(core::Side taker_side) const;

    // Hands one event to the listener, with in_callback_ set for the duration of the call.
    template <typename Event>
    void send(const Event& event);

    // Sends a rejection (always the last event of its call) and returns `reason`
    // for the caller to return.
    template <typename Result>
    Result reject(Operation operation, core::OrderId id, Result reason);

    OrderBookListener* listener_;  // never null: the shared NullListener when none is given
    std::int64_t next_seq_{1};     // sequence number of the next event; the first event is 1
    std::int64_t next_trade_{1};   // trade id of the next trade; the first trade has id 1
    bool in_callback_{false};      // true while a listener function runs and catches calls back in
                                   // (not a thread-safety mechanism)

    BookConfig config_;

    std::map<core::Price, Level, std::greater<>> bids_;
    std::map<core::Price, Level> asks_;
    std::unordered_map<core::OrderId, Level::iterator> orders_by_id_;

    // Scratch space for step_pro_rata, reused for every level, so matching stops allocating once
    // they have grown: one entry per order of the level, oldest first, and that order's iterator
    // at the same index. Cleared before each level is read; between matches they may still hold
    // iterators to orders that are gone, which are never read.
    std::vector<Allocation> allocations_;
    std::vector<Level::iterator> makers_;
};

} // namespace orderbook::book
