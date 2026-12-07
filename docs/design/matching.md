# Matching

## What matching adds

* Matching is the book's second role. A trader's request may trade with orders already resting in the book; a feed's report never does (see "Changing an order" in `book.md`).
* `submit_order(const OrderRequest&)` is the entry point for a new order. `OrderRequest` holds what a trader sends: `{ id, side, price, qty, arrival_time }`.
* An incoming order crosses when it can trade: a buy whose price is at or above the best ask, or a sell whose price is at or below the best bid.
* The order that arrives and trades is the taker; the resting order it trades with is the maker.

## The rules

* Price-time priority: the taker trades with the best price first and, within a price level, with the oldest order first (FIFO).
* A trade happens at the maker's price. A buy at 18748 against an ask at 18745 trades at 18745: the better price goes to the taker.
* The taker never trades beyond its own limit. Once the next maker's price is worse than the limit, matching stops.
* Whatever is left of the taker rests at its own limit price, not at the price where it traded.
* A maker that is filled leaves the book. A maker that is partly filled keeps its place in the queue and its arrival time, because it only gave up part of its claim.

## `submit_order` step by step

* **Check** the request: zero quantity and an id that is already in the book are refused. A refused request sends only `OrderRejected` and changes nothing; every check runs before anything is changed, so a request never trades and is then rejected.
* **Accept**: `OrderAccepted` reports the whole request as it was sent.
* **Match**: `match_orders` trades the request against the other side and returns the quantity left.
* **Rest or end**: if something is left, it is added to the book (`OrderAdded`); if not, the order ends without ever resting (`OrderEnded`, reason `Filled`).

| Result | When |
|---|---|
| `Rested` | nothing traded; the whole order rests |
| `PartiallyFilled` | some traded, the rest rests |
| `Filled` | all of it traded; nothing rests |
| `DuplicateOrderId`, `ZeroQuantity` | refused before any change |

## The events of a sweep

* Each maker touched sends a `Trade` at the maker's price, followed by the maker's own change: `OrderRemoved` (reason `Filled`) if it was used up, `OrderReduced` (reason `Filled`) if not. The taker's final event comes last and is the only one with `last = true`.
* Example: sells of 100 @ 10005 (order A, first) and 50 @ 10005 (order B) rest in the book. A buy of 120 @ 10006 (order C) arrives:

| seq | Event | Details |
|---|---|---|
| 3 | `OrderAccepted` | C, buy 120 @ 10006 |
| 4 | `Trade` | maker A, taker C, 100 @ 10005 |
| 5 | `OrderRemoved` | A, 100 @ 10005, `Filled` |
| 6 | `Trade` | maker B, taker C, 20 @ 10005 |
| 7 | `OrderReduced` | B, 30 left, by 20, `Filled` |
| 8 | `OrderEnded` | C, 0 left, `Filled`, `last = true` |

* The trade is its own event, and the maker's change follows separately, so a depth mirror only ever reads book-change events and a trade tape only reads trades.

## The matching loop

* `match_orders` is one loop. Each pass looks at the front order of the other side's best level, stops if there is none or its price is beyond the taker's limit, trades the smaller of the two quantities, and then removes or reduces the maker. It ends when nothing is left of the taker.
* It changes storage only through four private operations, each taking the resting side:

| Operation | What it does |
|---|---|
| `best_front(side)` | a copy of the front order of that side's best level, or nothing if the side is empty |
| `remove_front(side)` | removes that order (and its level if it empties); returns it |
| `reduce_front(side, by)` | shrinks that order and keeps its place; returns it after the cut |
| `insert_resting(order)` | puts an order at the back of its level (used for the remainder) |

* The loop only ever touches the front of the best level, so it needs no iterator into storage. When a level empties, the next `best_front` simply lands on the next level.
* `remove_front` and `reduce_front` assert that the side is not empty: they are only called right after `best_front` found a maker, so an empty side there is a bug, not a routine case.
* It is a loop, not a function calling itself once per maker: a sweep through 100,000 orders would otherwise go 100,000 calls deep.
* Each event is built from the order the change returned, so a reduced maker reports what it has left.

## A crossed book

* A book is crossed when its best bid is at or above its best ask (equal counts too: those two orders should have traded). `is_crossed()` reports it.
* It is separate from `check_invariants()`. A broken structure is always a bug, but a crossed book is a market state: a feed can leave the book crossed for a moment in the middle of a group of messages. So a book built from a feed is checked only at the end of a group, and `apply_add` can build a crossed book on purpose in tests.
* A book used for matching is never crossed after a `submit_order`. Debug builds check this with an `assert` on both ways out of `submit_order`.

## Alternatives considered

* Matching written inside `submit_order`: fine for one entry point, but any other call that may trade would need its own copy, so the loop is a separate function.
* The loop reading the level maps directly: shorter, but tied to this storage. Written over four operations, the same loop works for any storage that provides them.
* The loop holding iterators into a level: faster to write at first, but an iterator becomes invalid once its order or level is erased.

## References

- Donadio, S., Ghosh, S., & Rossier, R. (2022). *Developing High-Frequency Trading Systems*. Packt.
- Ghosh, S. (2023). *Building Low Latency Applications with C++*. Packt. https://github.com/PacktPublishing/Building-Low-Latency-Applications-with-CPP
- CME Group. *CME Globex Matching Algorithm Steps*. https://cmegroupclientsite.atlassian.net/wiki/spaces/EPICSANDBOX/pages/457218521
- Databento. *Constructing a limit order book*. https://databento.com/docs/examples/order-book/limit-order-book
- exchange-core. https://github.com/exchange-core/exchange-core
- Liquibook. https://github.com/enewhuis/liquibook
- CppTrader. https://github.com/chronoxor/CppTrader
