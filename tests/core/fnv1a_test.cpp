// Fnv1a: the 64-bit FNV-1a hash of the numbers added, in order.
//
// The expected values do not come from our own code: Boost's FNV-1a (boost/hash2/fnv1a.hpp) gave
// them for the same numbers, each fed as 8 bytes, lowest byte first. The start value is the
// standard one (RFC 9923).

#include <cstdint>

#include <gtest/gtest.h>

#include "orderbook/core/fnv1a.hpp"

using orderbook::core::Fnv1a;

TEST(Fnv1aTest, NothingAddedGivesTheStandardStartValue) {
    const Fnv1a hasher;

    EXPECT_EQ(hasher.value(), 0xcbf29ce484222325ULL);
}

TEST(Fnv1aTest, OneNumberGivesTheKnownHash) {
    Fnv1a hasher;
    hasher.add(1);

    EXPECT_EQ(hasher.value(), 0x89cd31291d2aefa4ULL);
}

// All eight bytes are different, so a byte skipped, read twice or taken in another order shows.
TEST(Fnv1aTest, EveryByteOfANumberCounts) {
    Fnv1a hasher;
    hasher.add(0x0102030405060708ULL);

    EXPECT_EQ(hasher.value(), 0x0c6d4496e17859d5ULL);
}

// Every bit is 1: no byte may lose its top bit.
TEST(Fnv1aTest, TheLargestNumberGivesTheKnownHash) {
    Fnv1a hasher;
    hasher.add(0xFFFFFFFFFFFFFFFFULL);

    EXPECT_EQ(hasher.value(), 0x8cf51a8bfca3883dULL);
}

// XOR with 0 changes nothing, but the multiplications still do: a field that is 0 is not skipped.
TEST(Fnv1aTest, AddingZeroChangesTheHash) {
    Fnv1a hasher;
    hasher.add(0);

    EXPECT_EQ(hasher.value(), 0xa8c7f832281a39c5ULL);
}

// The hash rolls on: the second number continues from the first one's result, and reading the
// value in between changes nothing.
TEST(Fnv1aTest, EachNumberContinuesFromTheLast) {
    Fnv1a hasher;
    hasher.add(1);
    EXPECT_EQ(hasher.value(), 0x89cd31291d2aefa4ULL);
    hasher.add(2);

    EXPECT_EQ(hasher.value(), 0x7717980363c8e066ULL);
}

// The same numbers in another order give another hash, so a changed queue order shows.
TEST(Fnv1aTest, TheOrderOfTheNumbersMatters) {
    Fnv1a one_then_two;
    one_then_two.add(1);
    one_then_two.add(2);
    Fnv1a two_then_one;
    two_then_one.add(2);
    two_then_one.add(1);

    EXPECT_NE(one_then_two.value(), two_then_one.value());
}
