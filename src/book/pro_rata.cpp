#include <algorithm>
#include <cstdint>
#include <span>

#include "orderbook/book/pro_rata.hpp"
#include "orderbook/core/types.hpp"

namespace {

// 128-bit integer (a GCC extension): open * incoming can be too big for 64 bits.
__extension__ typedef __int128 Int128;

}

namespace orderbook::book {

void share_pro_rata(
    std::span<Allocation> allocations,
    const core::Qty incoming,
    const core::Qty minimum
) {
    core::Qty total{0};
    for (const auto& [open, _] : allocations) {
        total += open;
    }

    if (incoming >= total) {
        for (auto& [open, share] : allocations) {
            share = open;
        }
        return;
    }

    // Every share is measured against the same total and incoming quantity; only left goes down.
    core::Qty left = incoming;
    for (auto& [open, share] : allocations) {
        const Int128 product = Int128{open.value()} * incoming.value();
        share = core::Qty{static_cast<std::int64_t>(product / total.value())};
        if (share < minimum) share = core::Qty{0};
        left -= share;
    }

    // The orders always have more room than there are lots left, so this ends with none left.
    for (auto& [open, share] : allocations) {
        if (left == core::Qty{0}) break;

        const core::Qty extra = std::min(open - share, left);
        share += extra;
        left -= extra;
    }
}

} // namespace orderbook::book
