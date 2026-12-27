// Do the made-up lists reach the cases that matter? A rule that holds for a thousand lists says
// nothing about a case none of them reached. These tests count what the same thousand lists do on
// every run, and fail when a change to the generators makes a case rare.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>
#include <rapidcheck.h>

#include "book_answers.hpp"
#include "feed_run.hpp"
#include "orderbook/book/order_book.hpp"
#include "random_run.hpp"

using namespace orderbook::book;
using namespace orderbook::core;

namespace {

constexpr int lists = 1000;
constexpr int often_enough = 50;   // times in all the lists together; the rarest has over 100

// How full the books became, and how often each result and reason was seen.
struct Reached {
    std::map<RejectReason, int> results;
    std::map<RemoveReason, int> removed;
    std::map<ReduceReason, int> reduced;
    std::map<EndReason, int> ended;
    std::map<std::pair<OrderType, TimeInForce>, int> accepted;
    std::size_t most_orders{0};
    std::size_t longest_queue{0};
    std::size_t most_levels{0};
    int most_trades_in_a_call{0};
    int ids_used_again{0};
    int late_requests{0};

    template <typename Run>
    void count_list(const Run& run) {
        for (const auto& [result, times] : run.results()) results[result] += times;
        int trades = 0;
        for (const BookEvent& event : run.events()) {
            if (std::holds_alternative<Trade>(event)) ++trades;
            if (const auto* e = std::get_if<OrderRemoved>(&event)) ++removed[e->reason];
            if (const auto* e = std::get_if<OrderReduced>(&event)) ++reduced[e->reason];
            if (const auto* e = std::get_if<OrderEnded>(&event)) ++ended[e->reason];
            if (const auto* e = std::get_if<OrderAccepted>(&event)) {
                ++accepted[{e->order_type, e->time_in_force}];
            }
            most_trades_in_a_call = std::max(most_trades_in_a_call, trades);
            if (std::visit([](const auto& e) { return e.last; }, event)) trades = 0;
        }
    }

    void look_at(const OrderBook& book) {
        const BookSnapshot snapshot = book.snapshot();
        most_orders = std::max(most_orders, snapshot.bids.size() + snapshot.asks.size());
        for (const std::vector<OrderRow>* side : {&snapshot.bids, &snapshot.asks}) {
            const std::vector<DepthLevel> levels = test_utils::count_levels(*side);
            most_levels = std::max(most_levels, levels.size());
            for (const DepthLevel& level : levels) {
                longest_queue = std::max(longest_queue, level.order_count);
            }
        }
    }
};

template <typename Key>
void expect_often(const std::map<Key, int>& counts, Key key, const std::string& what) {
    const auto found = counts.find(key);
    EXPECT_GE(found == counts.end() ? 0 : found->second, often_enough) << what;
}

// Every value of a result enum, from its first to `last`.
template <typename Result>
void expect_every(const Reached& reached, Result last, const std::string& name) {
    for (int value = 0; value <= static_cast<int>(last); ++value) {
        const auto result = static_cast<Result>(value);
        expect_often(reached.results, RejectReason{result}, name + " number " +
                                                            std::to_string(value));
    }
}

// The same lists on every run: list `number` always comes from the same seed. Sizes grow from 0 to
// 99 and start again, close to what RapidCheck does.
template <typename T>
T make(const rc::Gen<T>& gen, int number, int part) {
    return gen(rc::Random{static_cast<std::uint64_t>(2 * number + part)}, number % 100).value();
}

} // namespace

TEST(RandomLists, ReachEveryCaseOfTheTraderCalls) {
    Reached reached;
    for (int number = 0; number < lists; ++number) {
        random_run::RandomRun run{make(random_run::any_venue(), number, 0)};
        for (const random_run::Action& action : make(random_run::any_actions(), number, 1)) {
            run.perform(action);
            reached.look_at(run.book());
        }
        reached.count_list(run);
        reached.ids_used_again += run.ids_used_again();
        reached.late_requests += run.late_requests();
    }

    expect_every(reached, SubmitResult::InvalidOwnerId, "SubmitResult");
    expect_every(reached, ModifyResult::InvalidOwnerId, "ModifyResult");
    expect_every(reached, CancelResult::InvalidOwnerId, "CancelResult");
    for (const OrderType type : {OrderType::Limit, OrderType::Market}) {
        for (int value = 0; value <= static_cast<int>(TimeInForce::GTD); ++value) {
            expect_often(reached.accepted, {type, static_cast<TimeInForce>(value)},
                         std::string{type == OrderType::Limit ? "limit" : "market"} +
                             " order, time in force number " + std::to_string(value));
        }
    }
    expect_often(reached.removed, RemoveReason::Cancelled, "removed: Cancelled");
    expect_often(reached.removed, RemoveReason::Modified, "removed: Modified");
    expect_often(reached.removed, RemoveReason::Filled, "removed: Filled");
    expect_often(reached.removed, RemoveReason::Expired, "removed: Expired");
    expect_often(reached.removed, RemoveReason::SelfMatch, "removed: SelfMatch");
    expect_often(reached.reduced, ReduceReason::Modified, "reduced: Modified");
    expect_often(reached.reduced, ReduceReason::Filled, "reduced: Filled");
    expect_often(reached.reduced, ReduceReason::SelfMatch, "reduced: SelfMatch");
    expect_often(reached.ended, EndReason::Filled, "ended: Filled");
    expect_often(reached.ended, EndReason::NoLiquidity, "ended: NoLiquidity");
    expect_often(reached.ended, EndReason::InsufficientQty, "ended: InsufficientQty");
    expect_often(reached.ended, EndReason::ProtectionLimit, "ended: ProtectionLimit");
    expect_often(reached.ended, EndReason::SelfMatch, "ended: SelfMatch");

    EXPECT_GE(reached.ids_used_again, often_enough);
    EXPECT_GE(reached.late_requests, often_enough);
    EXPECT_GE(reached.most_orders, 40u);
    EXPECT_GE(reached.longest_queue, 8u);
    EXPECT_GE(reached.most_levels, 8u);
    EXPECT_GE(reached.most_trades_in_a_call, 5);
}

TEST(RandomLists, ReachEveryCaseOfTheFeedCalls) {
    Reached reached;
    for (int number = 0; number < lists; ++number) {
        feed_run::FeedRun run{make(test_utils::any_scale(), number, 1)};
        for (const feed_run::Message& message : make(feed_run::any_messages(), number, 0)) {
            run.receive(message);
            reached.look_at(run.book());
        }
        reached.count_list(run);
        reached.ids_used_again += run.ids_used_again();
        reached.late_requests += run.late_messages();
    }

    expect_every(reached, ApplyAddResult::QuantityTooLarge, "ApplyAddResult");
    expect_every(reached, ApplyCancelResult::UnknownOrderId, "ApplyCancelResult");
    expect_every(reached, ApplyModifyResult::QuantityTooLarge, "ApplyModifyResult");
    expect_every(reached, ApplyReduceResult::ZeroQuantity, "ApplyReduceResult");
    expect_every(reached, ApplyReplaceResult::QuantityTooLarge, "ApplyReplaceResult");
    expect_every(reached, ApplyExecuteResult::ZeroQuantity, "ApplyExecuteResult");

    EXPECT_GE(reached.ids_used_again, often_enough);
    EXPECT_GE(reached.late_requests, often_enough);
    EXPECT_GE(reached.most_orders, 40u);
    EXPECT_GE(reached.longest_queue, 8u);
}
