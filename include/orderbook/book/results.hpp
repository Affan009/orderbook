#pragma once

#include <cstdint>

namespace orderbook::book {

// Results of the trader calls: requests that may trade.
// Tells the result of an order submission to the book.
enum class SubmitResult : std::uint8_t {
    Rested, PartiallyFilled, Filled, Cancelled,
    InvalidOrderId, InvalidSide, DuplicateOrderId, ZeroQuantity,
    QuantityTooLarge, MarketWithPrice, MissingPrice, MissingExpireDate,
    DateWithoutGtd, InvalidExpireDate, InvalidOwnerId
};
enum class CancelResult : std::uint8_t { Cancelled, UnknownOrderId, InvalidOwnerId };
// Tells the result of a trader's modify; only Unchanged and KeptPriority keep the order's place.
enum class ModifyResult : std::uint8_t {
    Unchanged, LostPriority, KeptPriority, PartiallyFilled,
    Filled, Cancelled, UnknownOrderId, ZeroQuantity, QuantityTooLarge,
    MarketWithPrice, MissingPrice, InvalidOwnerId
};

// Results of the apply_ calls: copies of what a feed reported; these never trade.
// Tells the result of an order addition/cancellation to the book.
enum class ApplyAddResult : std::uint8_t {
    Accepted, InvalidOrderId, InvalidSide, DuplicateOrderId, ZeroQuantity, QuantityTooLarge
};
enum class ApplyCancelResult : std::uint8_t { Cancelled, UnknownOrderId };

// Tells the result of an order modification/reduction/replacement to the book.
enum class ApplyModifyResult : std::uint8_t {
    Modified, UnknownOrderId, ZeroQuantity, QuantityTooLarge
};
enum class ApplyReduceResult : std::uint8_t {
    Reduced, Removed, OverReduced, UnknownOrderId, ZeroQuantity
};
enum class ApplyReplaceResult : std::uint8_t {
    Replaced, InvalidOrderId, UnknownOrderId, DuplicateOrderId, ZeroQuantity, QuantityTooLarge
};

// Tells the result of a feed's execution report.
enum class ApplyExecuteResult : std::uint8_t {
    PartiallyFilled, Filled, Overfilled,
    UnknownOrderId, ZeroQuantity
};

} // namespace orderbook::book
