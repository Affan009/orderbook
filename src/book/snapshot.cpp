#include "orderbook/book/snapshot.hpp"
#include "orderbook/core/fnv1a.hpp"
#include "orderbook/core/types.hpp"

namespace orderbook::book {

namespace {

// Adds one list: its side, how many rows follow, then every field of every row. A row does not
// name its side, so without it a bid would hash like the same order as an ask.
void hash_list(core::Fnv1a& hasher, core::Side side, const std::vector<OrderRow>& rows) {
    hasher.add(static_cast<std::uint64_t>(side));
    hasher.add(rows.size());
    for (const auto& [id, owner, time_in_force, expire_date, self_match_group,
                  price, open_qty, executed_qty, arrival_time] : rows) {
        hasher.add(static_cast<std::uint64_t>(id.value()));
        hasher.add(static_cast<std::uint64_t>(owner.value()));
        hasher.add(static_cast<std::uint64_t>(time_in_force));

        hasher.add(static_cast<std::uint64_t>(static_cast<int>(expire_date.year())));
        hasher.add(static_cast<std::uint64_t>(static_cast<unsigned>(expire_date.month())));
        hasher.add(static_cast<std::uint64_t>(static_cast<unsigned>(expire_date.day())));

        hasher.add(static_cast<std::uint64_t>(self_match_group));
        hasher.add(static_cast<std::uint64_t>(price.value()));
        hasher.add(static_cast<std::uint64_t>(open_qty.value()));
        hasher.add(static_cast<std::uint64_t>(executed_qty.value()));
        hasher.add(static_cast<std::uint64_t>(arrival_time.time_since_epoch().count()));
    }
}

// Like hash_list, with only the fields a public feed shows. All nine are named on purpose: a new
// field stops the build here until someone decides whether it is public.
void hash_public_list(core::Fnv1a& hasher, core::Side side, const std::vector<OrderRow>& rows) {
    hasher.add(static_cast<std::uint64_t>(side));
    hasher.add(rows.size());
    for (const auto& [id, owner, time_in_force, expire_date, self_match_group,
                  price, open_qty, executed_qty, arrival_time] : rows) {
        hasher.add(static_cast<std::uint64_t>(id.value()));
        hasher.add(static_cast<std::uint64_t>(price.value()));
        hasher.add(static_cast<std::uint64_t>(open_qty.value()));
    }
}

} // namespace

std::uint64_t state_hash(const BookSnapshot& snapshot) {
    core::Fnv1a hasher;
    hash_list(hasher, core::Side::Buy, snapshot.bids);
    hash_list(hasher, core::Side::Sell, snapshot.asks);
    return hasher.value();
}

std::uint64_t public_state_hash(const BookSnapshot& snapshot) {
    core::Fnv1a hasher;
    hash_public_list(hasher, core::Side::Buy, snapshot.bids);
    hash_public_list(hasher, core::Side::Sell, snapshot.asks);
    return hasher.value();
}

} // namespace orderbook::book
