#pragma once

#include <cassert>
#include <chrono>
#include <compare>
#include <cstdint>
#include <functional>

namespace orderbook::core {

// StrongType template to differentiate among some whole-
// number values by adding a Tag.
// Tag itself is never used inside the template.
// This way Price cannot be passed where OrderId is expected.
template <typename Tag>
class StrongType {
public:
    // Constructor is explicit to avoid silent conversions.
    constexpr explicit StrongType(std::int64_t value) : value_{value} {}
    constexpr std::int64_t value() const { return value_; }
    constexpr auto operator<=>(const StrongType&) const = default;

private:
    std::int64_t value_;
};

// Price type counts the number of ticks, and not currencies (dollars or rupees).
using Price = StrongType<struct PriceTag>;

// PriceDelta counts a distance between two prices in ticks, like a duration next to a time point.
// It is kept apart from Price, so a distance can never be used as a price level.
using PriceDelta = StrongType<struct PriceDeltaTag>;

// OrderId type works as an identifier for orders.
// They are used for cancelling or modifying an order.
using OrderId = StrongType<struct OrderIdTag>;

// Never a real order id: stands for "no order" (a trade's unknown taker).
inline constexpr OrderId no_order_id{0};

// OwnerId names the firm an order belongs to; a trader call acts only on its own firm's orders.
using OwnerId = StrongType<struct OwnerIdTag>;

// Never a real owner: stands for "no owner" (a feed's order, which no trader call can touch).
inline constexpr OwnerId no_owner{0};

// An identifier for trades, a later correction or bust can refer to it.
using TradeId = StrongType<struct TradeIdTag>;

// Qty type counts the number of lots in steps of lot size. It is never negative!
class Qty {
public:
    constexpr explicit Qty(std::int64_t value) : value_{value} {
        // Only checked in debug builds, and removed in release preset.
        assert(value >= 0 && "Quantity must always be non-negative");
    }
    constexpr std::int64_t value() const { return value_; }
    constexpr auto operator<=>(const Qty&) const = default;

    constexpr Qty& operator+=(Qty other) { *this = Qty{ value_ + other.value_ }; return *this; }
    constexpr Qty& operator-=(Qty other) { *this = Qty{ value_ - other.value_ }; return *this; }

private:
    std::int64_t value_;
};

constexpr Qty operator+(Qty a, Qty b) { a += b; return a; }
constexpr Qty operator-(Qty a, Qty b) { a -= b; return a; }

// Side clarifies the side of the order (Buy or Sell).
// No order has the "None" value, only a trade with no aggressor.
enum class Side : std::uint8_t { Buy, Sell, None };

// Timestamp is the arrival time of an order, measured in nanoseconds.
// The exchange provides this to the orderbook.
using Timestamp = std::chrono::sys_time<std::chrono::nanoseconds>;

// A date in the market's own calendar (FIX LocalMktDate), never worked out from a UTC Timestamp.
using MarketDate = std::chrono::year_month_day;
// "No date": year_month_day{} is year 0, month 0, day 0, which is never ok().
inline constexpr MarketDate no_market_date{};

// How many stored units make one whole unit.
// It is used only when converting to or from real-world values (loading or displaying data).
// (The book never uses it, it only works in ticks and steps).
inline constexpr std::int64_t fixed_point_scale = 1'000'000'000;

// TickSize is the size of one price step, counted in billionths of a currency unit.
// Ex: 0.01 currency unit = fixed_point_scale / 100.
using TickSize = StrongType<struct TickSizeTag>;

// LotSize is the size of smallest tradable quantity, counted in billionths of a unit.
// Ex: 1 share = fixed_point_scale, or 0.001 BTC step = fixed_point_scale / 1000.
using LotSize = StrongType<struct LotSizeTag>;

// SeqNum numbers the events of one book: 1, 2, 3, ... with no gaps,
// so a reader can spot a missed event.
using SeqNum = StrongType<struct SeqNumTag>;

} // namespace orderbook::core

// Specialization of std::hash to allow hashing of a
// StrongType using the hash of the number inside it.
// (std::unordered_map<> requires this)
template <typename Tag>
struct std::hash<orderbook::core::StrongType<Tag>> {
    std::size_t operator()(const orderbook::core::StrongType<Tag>& x) const noexcept {
        return std::hash<std::int64_t>{}(x.value());
    }
};
