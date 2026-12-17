#include <cstddef>
#include <cstdint>
#include <vector>

#include <gtest/gtest.h>

#include "orderbook/book/pro_rata.hpp"
#include "orderbook/core/types.hpp"

using orderbook::book::Allocation;
using orderbook::book::share_pro_rata;
using orderbook::core::Qty;

namespace {

using Lots = std::vector<std::int64_t>;

// Shares `incoming` lots among orders with these open quantities, oldest first, and returns
// each order's share. Every share starts at 999, so one the function forgets to write shows up.
Lots shares(const Lots& open, std::int64_t incoming, std::int64_t minimum) {
    std::vector<Allocation> orders;
    for (const auto lots : open) {
        orders.push_back(Allocation{.open = Qty{lots}, .share = Qty{999}});
    }

    share_pro_rata(orders, Qty{incoming}, Qty{minimum});

    Lots result;
    for (std::size_t i = 0; i < orders.size(); ++i) {
        EXPECT_EQ(orders[i].open.value(), open[i]) << "the open quantity must not change";
        result.push_back(orders[i].share.value());
    }
    return result;
}

}  // namespace

// ---- The proportion and the leftover ----

TEST(ProRata, SharesFollowOpenQuantity) {
    EXPECT_EQ(shares({10, 30, 60}, 50, 1), (Lots{5, 15, 30}));
}

TEST(ProRata, SharesRoundDownAndTheLeftoverGoesToTheOldest) {
    // 1.5, 4.5 and 3 round down to 1, 4 and 3, which leaves one lot.
    EXPECT_EQ(shares({4, 12, 8}, 9, 1), (Lots{2, 4, 3}));
    // 66.7 and 133.3: the numbers in Eurex's example (T7 Functional Reference Part 1, p. 139).
    EXPECT_EQ(shares({100, 200}, 200, 1), (Lots{67, 133}));
}

TEST(ProRata, WhenEveryShareIsZeroTheOldestOrdersTakeIt) {
    EXPECT_EQ(shares({1, 1, 1, 1, 1, 1}, 4, 1), (Lots{1, 1, 1, 1, 0, 0}));
}

TEST(ProRata, LeftoverMovesOnWhenTheOldestIsFull) {
    // Every share is under the minimum, so all 4 lots are left over: 2 fill the first order.
    EXPECT_EQ(shares({2, 3, 10}, 4, 3), (Lots{2, 2, 0}));
}

TEST(ProRata, SingleOrderTakesTheWholeIncomingQuantity) {
    EXPECT_EQ(shares({100}, 30, 1), (Lots{30}));
}

// ---- The minimum ----

TEST(ProRata, ShareUnderTheMinimumBecomesZero) {
    EXPECT_EQ(shares({10, 25, 5}, 12, 1), (Lots{4, 7, 1}));
    EXPECT_EQ(shares({10, 25, 5}, 12, 2), (Lots{5, 7, 0}));
}

TEST(ProRata, ShareEqualToTheMinimumIsKept) {
    EXPECT_EQ(shares({10, 30}, 8, 2), (Lots{2, 6}));
    // The newest order's share is exactly 2, so it is not lost to the oldest.
    EXPECT_EQ(shares({30, 10}, 8, 2), (Lots{6, 2}));
}

TEST(ProRata, MinimumDoesNotApplyToTheLeftover) {
    EXPECT_EQ(shares({10, 10, 10}, 10, 3), (Lots{4, 3, 3}));
}

TEST(ProRata, MinimumOfZeroAndOneAreTheSame) {
    EXPECT_EQ(shares({4, 12, 8}, 9, 0), shares({4, 12, 8}, 9, 1));
}

// ---- CME's published examples, minimum 2 ----

TEST(ProRata, MatchesCmeExamples) {
    // "Matching Algorithm Steps", Pro Rata example. The 3 lots it leaves go to order 1.
    EXPECT_EQ(shares({5, 9, 57, 4, 28, 300}, 50, 2), (Lots{3, 0, 7, 0, 3, 37}));
    // "Fill Messaging Behavior", after the TOP step: 14 + 2 leftover lots are one fill of 16.
    EXPECT_EQ(shares({25, 50, 10}, 50, 2), (Lots{16, 29, 5}));
    // "Supported Matching Algorithms", displayed quantity: the oldest order is filled.
    EXPECT_EQ(shares({5, 20, 8, 2}, 20, 2), (Lots{5, 11, 4, 0}));
}

// ---- The whole level ----

TEST(ProRata, EveryOrderFillsWhenTheLevelIsTaken) {
    EXPECT_EQ(shares({5, 9}, 14, 1), (Lots{5, 9}));
    EXPECT_EQ(shares({5, 9}, 20, 1), (Lots{5, 9}));
    // The minimum only matters when there is something to share out.
    EXPECT_EQ(shares({5, 9}, 14, 10), (Lots{5, 9}));
}

// ---- Safety ----

TEST(ProRata, VeryLargeQuantitiesDoNotOverflow) {
    constexpr std::int64_t huge = 4'000'000'000'000'000'000;
    EXPECT_EQ(shares({huge, huge}, huge, 1), (Lots{huge / 2, huge / 2}));
}

TEST(ProRata, EveryLotIsGivenOutAndNoOrderGetsTooMuch) {
    // Every level of three orders of 1 to 6 lots, every incoming quantity up to 20, minimum 0 to 3.
    for (std::int64_t a = 1; a <= 6; ++a)
    for (std::int64_t b = 1; b <= 6; ++b)
    for (std::int64_t c = 1; c <= 6; ++c)
    for (std::int64_t incoming = 1; incoming <= 20; ++incoming)
    for (std::int64_t minimum = 0; minimum <= 3; ++minimum) {
        SCOPED_TRACE(::testing::Message() << a << "/" << b << "/" << c << ", incoming "
                                          << incoming << ", minimum " << minimum);
        const Lots got = shares({a, b, c}, incoming, minimum);
        ASSERT_EQ(got.size(), 3U);
        ASSERT_LE(got[0], a);
        ASSERT_LE(got[1], b);
        ASSERT_LE(got[2], c);
        ASSERT_EQ(got[0] + got[1] + got[2], incoming < a + b + c ? incoming : a + b + c);
    }
}
