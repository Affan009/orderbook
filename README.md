# orderbook

[![CI](https://github.com/Affan009/orderbook/actions/workflows/ci.yml/badge.svg)](https://github.com/Affan009/orderbook/actions/workflows/ci.yml)

A C++ implementation of a limit order book.

## Background

* A limit order book is a structure that holds the bids and asks of an instrument sorted by price and time.
* Bids are the prices quoted for the resting buy orders of the instrument, while asks are the prices quoted for the resting sell orders of the instrument.
* A matching engine matches buy and sell orders to execute a trade. It does so in accordance with price-time priority, which means best price orders match first, and on same price those that were first are matched. A book can instead be set to pro-rata, where the orders at the best price share each incoming order by size.
* I am building this to gain experience in low latency C++ development, especially in the context of high frequency trading.

## Build

* Requirements: C++23, GCC 15.2.0, CMake >= 3.22, Ninja 1.13.2, libgtest-dev 1.17, librapidcheck-dev

* Three build presets are available: `release` which enables compiler optimizations, `asan` compiles without optimizations and enables sanitizers: AddressSanitizer and UndefinedBehaviorSanitizer for debugging, and `release-sanitized` runs the same sanitizers on optimized code.

```bash
# configure preset
cmake --preset <preset>

# build preset
cmake --build --preset <preset>

# run tests for the preset
ctest --preset <preset>
```

* All presets turn on the standard library's own checks (`_GLIBCXX_ASSERTIONS`): a mistake such as an index past the end of a vector stops the program.
* Everything was tested on Ubuntu 26.04.
* Every push is built and tested on GitHub Actions (`.github/workflows/ci.yml`): all three presets on Ubuntu 26.04, with compiler warnings treated as errors.

## Usage

* Libraries: `orderbook::core` (value types) and `orderbook::book` (the order book, links `core`).
* Linking: add this repository with `add_subdirectory(orderbook)`, then `target_link_libraries(<target> PRIVATE orderbook::book)`.
* Units: prices are whole numbers of ticks, quantities whole numbers of lots.

### Example

* A sell of 30 rests at 10000, then a buy of 50 at 10000 trades with it, and the other 20 of the buy rest.

```cpp
#include <chrono>
#include <iostream>

#include "orderbook/book/order_book.hpp"

using namespace std::chrono_literals;
using namespace orderbook::core;
using namespace orderbook::book;

// A listener overrides only the events it wants; here, every trade is printed.
struct TradePrinter final : OrderBookListener {
    void on_trade(const Trade& trade) noexcept override {
        std::cout << trade.qty.value() << " @ " << trade.price.value() << '\n';
    }
};

int main() {
    TradePrinter printer;
    OrderBook book{printer};

    // A sell of 30 rests at 10000; a buy of 50 at 10000 takes it, and its other 20 rest.
    (void)book.submit_order({.id = OrderId{1}, .owner = OwnerId{2}, .side = Side::Sell,
                             .price = Price{10000}, .total_qty = Qty{30},
                             .arrival_time = Timestamp{1ns}});
    (void)book.submit_order({.id = OrderId{2}, .owner = OwnerId{1}, .side = Side::Buy,
                             .price = Price{10000}, .total_qty = Qty{50},
                             .arrival_time = Timestamp{2ns}});

    std::cout << "best bid " << book.best_bid()->value() << '\n';
}
```

```text
30 @ 10000
best bid 10000
```

### Orders and settings

| What | Choices |
|---|---|
| Order type | `Limit`, `Market` |
| Time in force | `GTC`, `GFD` (until the end of its trading day), `GTD` (until a given date), `IOC`, `FOK` |
| Self-match prevention (per request) | `CancelNewest`, `CancelOldest`, `CancelBoth`, `Decrement`, or none; groups let one firm's desks trade with each other |

| `BookConfig` setting | Default | What it does |
|---|---|---|
| `protection_band` | none | how far past the best opposite price a market order may trade |
| `self_match_default` | none | the self-match mode for requests that name none |
| `match_rule` | `MatchRule::Fifo` | `Fifo` (price-time priority) or `ProRata` (shared by size) |
| `pro_rata_minimum` | 1 | under pro-rata, the smallest share an order is given; a smaller one becomes 0 |

* Not in this book: stop orders, icebergs, post-only and pegged orders, and auctions. A book holds one instrument and is used from one thread.

## Documentation

* `docs/design/core.md`: value types.
* `docs/design/book.md`: storage, operations, owners, a feed's reset, the end of the trading day, queries and level views, invariant checker.
* `docs/design/events.md`: events and the listener.
* `docs/design/matching.md`: matching rules, order types (limit, market, a protection limit for market orders), time in force (GTC, GFD, GTD, IOC, FOK), self-match prevention, the matching loop, pro-rata, a trader's modify, executions reported by a feed, crossed books.
* `docs/design/snapshot.md`: a copy of the book, and hashes to compare two books or two runs.

## Contributing

* Issues accepted, pull requests not accepted.
