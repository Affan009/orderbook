#pragma once

// Utilities for the book tests: readable printing of every event and result,
// and a listener that records every event in order.

#include <ostream>
#include <variant>
#include <vector>

#include "orderbook/book/order_book.hpp"

// ---------- Readable failure messages ----------
// GoogleTest prints unknown structs as raw bytes. These overloads make a failing comparison show
// the fields. They must live in the events' namespace so GoogleTest finds them, and they are
// `inline` because this header is included by more than one test file.
namespace orderbook::book {
inline void PrintTo(const OrderAdded& e, std::ostream* os) {
    *os << "Added{seq=" << e.seq.value() << " id=" << e.id.value()
        << " side=" << static_cast<int>(e.side)
        << " price=" << e.price.value() << " qty=" << e.qty.value() << " last=" << e.last << "}";
}
inline void PrintTo(const OrderReduced& e, std::ostream* os) {
    *os << "Reduced{seq=" << e.seq.value() << " id=" << e.id.value()
        << " side=" << static_cast<int>(e.side)
        << " price=" << e.price.value() << " qty=" << e.qty.value() << " by=" << e.by.value()
        << " reason=" << static_cast<int>(e.reason) << " last=" << e.last << "}";
}
inline void PrintTo(const OrderRemoved& e, std::ostream* os) {
    *os << "Removed{seq=" << e.seq.value() << " id=" << e.id.value()
        << " side=" << static_cast<int>(e.side)
        << " price=" << e.price.value() << " qty=" << e.qty.value()
        << " reason=" << static_cast<int>(e.reason) << " last=" << e.last << "}";
}
inline void PrintTo(const OrderRejected& e, std::ostream* os) {
    *os << "Rejected{seq=" << e.seq.value() << " operation=" << static_cast<int>(e.operation)
        << " id=" << e.id.value() << " reason=(alternative " << e.reason.index() << ", value ";
    std::visit([os](auto value) { *os << static_cast<int>(value); }, e.reason);
    *os << ") last=" << e.last << "}";
}
inline void PrintTo(const Trade& e, std::ostream* os) {
    *os << "Trade{seq=" << e.seq.value() << " maker=" << e.maker_id.value()
        << " taker=" << e.taker_id.value() << " aggressor=" << static_cast<int>(e.aggressor)
        << " price=" << e.price.value() << " qty=" << e.qty.value() << " last=" << e.last << "}";
}
inline void PrintTo(const OrderAccepted& e, std::ostream* os) {
    *os << "Accepted{seq=" << e.seq.value() << " id=" << e.id.value()
        << " side=" << static_cast<int>(e.side)
        << " price=" << e.price.value() << " qty=" << e.qty.value()
        << " arrival_ns=" << e.arrival_time.time_since_epoch().count() << " last=" << e.last
        << "}";
}
inline void PrintTo(const OrderEnded& e, std::ostream* os) {
    *os << "Ended{seq=" << e.seq.value() << " id=" << e.id.value() << " qty=" << e.qty.value()
        << " reason=" << static_cast<int>(e.reason) << " last=" << e.last << "}";
}
// Results print by name, so a failed result check reads "Rested vs Filled", not two numbers.
inline void PrintTo(SubmitResult r, std::ostream* os) {
    switch (r) {
        case SubmitResult::Rested: *os << "Rested"; return;
        case SubmitResult::PartiallyFilled: *os << "PartiallyFilled"; return;
        case SubmitResult::Filled: *os << "Filled"; return;
        case SubmitResult::DuplicateOrderId: *os << "DuplicateOrderId"; return;
        case SubmitResult::ZeroQuantity: *os << "ZeroQuantity"; return;
    }
    *os << "SubmitResult(" << static_cast<int>(r) << ")";
}
} // namespace orderbook::book

namespace test_utils {

// Writes down every event it receives, in order, as BookEvents (one value holding any event).
class RecordingListener final : public orderbook::book::OrderBookListener {
public:
    using OrderAdded = orderbook::book::OrderAdded;
    using OrderReduced = orderbook::book::OrderReduced;
    using OrderRemoved = orderbook::book::OrderRemoved;
    using OrderRejected = orderbook::book::OrderRejected;
    using Trade = orderbook::book::Trade;
    using OrderAccepted = orderbook::book::OrderAccepted;
    using OrderEnded = orderbook::book::OrderEnded;

    void on_added(const OrderAdded& e) noexcept override { events.emplace_back(e); }
    void on_reduced(const OrderReduced& e) noexcept override { events.emplace_back(e); }
    void on_removed(const OrderRemoved& e) noexcept override { events.emplace_back(e); }
    void on_rejected(const OrderRejected& e) noexcept override { events.emplace_back(e); }
    void on_trade(const Trade& e) noexcept override { events.emplace_back(e); }
    void on_accepted(const OrderAccepted& e) noexcept override { events.emplace_back(e); }
    void on_ended(const OrderEnded& e) noexcept override { events.emplace_back(e); }

    std::vector<orderbook::book::BookEvent> events;
};

} // namespace test_utils
