#pragma once

// How large the prices, quantities and times of the random tests are. The made-up lists use small
// numbers, easy to read when a rule breaks; a Scale moves them to where a book could go wrong.

#include <chrono>
#include <cstdint>
#include <limits>
#include <ostream>

#include <rapidcheck.h>

#include "orderbook/core/types.hpp"

namespace test_utils {

// Added to every price of a list, which are 100 to 119: usually nothing; or it moves them around
// zero, or up or down to the last price there is.
enum class PriceShift : std::int64_t {
    None = 0,
    AroundZero = -105,
    ToHighest = std::numeric_limits<std::int64_t>::max() - 119,
    ToLowest = std::numeric_limits<std::int64_t>::min()   // price() leaves out the 100
};

struct Scale {
    PriceShift shift;
    // Every quantity is multiplied by this. With the large one, an order of 50 is just below
    // max_order_qty.
    std::int64_t lot;

    orderbook::core::Price price(int in_list) const {
        const int from = (shift == PriceShift::ToLowest) ? in_list - 100 : in_list;
        return orderbook::core::Price{static_cast<std::int64_t>(shift) + from};
    }
    orderbook::core::Qty qty(int in_list) const { return orderbook::core::Qty{in_list * lot}; }
};

inline std::ostream& operator<<(std::ostream& os, const Scale& scale) {
    if (scale.shift == PriceShift::None) os << "prices as they are";
    if (scale.shift == PriceShift::AroundZero) os << "prices around zero (100 is -5)";
    if (scale.shift == PriceShift::ToHighest) os << "highest prices (119 is the last)";
    if (scale.shift == PriceShift::ToLowest) os << "lowest prices (100 is the last)";
    if (scale.lot != 1) os << ", quantities times " << scale.lot;
    return os;
}

inline rc::Gen<Scale> any_scale() {
    return rc::gen::construct<Scale>(
        rc::gen::weightedElement<PriceShift>({{5, PriceShift::None},
                                              {1, PriceShift::AroundZero},
                                              {1, PriceShift::ToHighest},
                                              {1, PriceShift::ToLowest}}),
        rc::gen::weightedElement<std::int64_t>({{3, 1}, {1, 19'999'999'981}}));
}

// The time of the action with this number. Three in a row share one, and now and then the clock
// steps back: the book must go by the order they came in.
inline orderbook::core::Timestamp time_of(int number) {
    return orderbook::core::Timestamp{std::chrono::seconds{number / 3 * 7 % 50}};
}

} // namespace test_utils
