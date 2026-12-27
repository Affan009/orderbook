# Matching

## What matching adds

* Matching is the book's second role. A trader's request may trade with orders already resting in the book; a feed's report never does (see "Changing an order" in `book.md`).
* `submit_order(const OrderRequest&)` is the entry point for a new order. `OrderRequest` holds what a trader sends: `{ id, owner, side, order_type, price, total_qty, arrival_time, time_in_force, expire_date, self_match, self_match_group }`.
* An incoming order crosses when it can trade: a buy whose price is at or above the best ask, or a sell whose price is at or below the best bid.
* The order that arrives and trades is the taker; the resting order it trades with is the maker.

## The rules

* Price-time priority: the taker trades with the best price first and, within a price level, with the oldest order first (FIFO). This is the default; a book can be built to share each level by size instead (see "Pro-rata").
* A trade happens at the maker's price. A buy at 18748 against an ask at 18745 trades at 18745: the better price goes to the taker.
* The taker never trades beyond its own limit. Once the next maker's price is worse than the limit, matching stops.
* Whatever is left of the taker rests at its own limit price, not at the price where it traded.
* A maker that is filled leaves the book. A maker that is partly filled keeps its place in the queue and its arrival time, because it only gave up part of its claim.

## Order type

* `order_type` says what the price means. A request that does not set it is `Limit`, so a request written before it existed behaves as it did.

| `OrderType` | Price | What happens to the order |
|---|---|---|
| `Limit` | required | trades at its price or better; what is left follows its time in force |
| `Market` | none | trades at whatever the other side offers, best price first, until it is filled, the side is empty, or it reaches the book's protection limit; it never rests |

* `price` is a `std::optional<Price>`: a limit order must carry one and a market order must not. A limit order without a price is refused (`MissingPrice`), and so is a market order with one (`MarketWithPrice`). The type is a field of its own, so a forgotten price is refused instead of turning a limit order into a market sweep.
* No price value stands for "no price": 0 is a real price for some instruments, such as spreads, so an empty optional is the only way to say "none".
* A market order never rests, whatever its time in force: what is left is cancelled (`OrderEnded`, reason `NoLiquidity`), and the result is `Cancelled`. A market `FOK` trades only if the other side holds enough within its limit (the whole side when the book has no protection band).
* `match_orders` and `can_fill` take their limit as a `std::optional<Price>`: a limit order passes its price, and a market order passes its protection limit, which is empty (no limit) when the book has no band.
* Example: sells of 60 @ 18745, 30 @ 18750 and 50 @ 18760 rest in the book (sequence numbers 1 to 3). A market buy of 100 arrives, `GTC`. It takes the first two levels and 10 of the 50 at 18760, which keep their place with 40 left:

| seq | Event | Details |
|---|---|---|
| 4 | `OrderAccepted` | buy 100, `Market`, no price, `GTC` |
| 5–8 | `Trade`, `OrderRemoved` (twice) | 60 @ 18745, then 30 @ 18750 |
| 9 | `Trade` | 10 @ 18760 |
| 10 | `OrderReduced` | the maker at 18760, 40 left |
| 11 | `OrderEnded` | 0 unfilled, `Filled`, `last = true` |

### The protection limit

* A market order takes whatever the other side offers. On a thin side that can be a disaster: with asks of 60 @ 18745, 30 @ 18750 and then nothing until 19500, a market buy of 100 pays 19500 for its last 10. The protection limit stops it at a fixed distance from where the market was when it arrived, and cancels the rest.
* It is a book setting, chosen by whoever runs the venue and fixed when the book is built: `OrderBook(listener, BookConfig{.protection_band = PriceDelta{10}})`. `BookConfig` holds the book's settings; `protection_band` is a `PriceDelta` (a distance in ticks, see `core.md`), and empty by default, which means no limit.
* A negative band throws `std::invalid_argument`, because it comes from configuration and must be caught in every build. A band of 0 is allowed: only the best price may trade.
* `protection_limit(taker_side)` works out the limit: the best ask + band for a buy, the best bid − band for a sell. It is empty when there is no band, or when the other side is empty (nothing can trade, so no limit is needed).
* The limit is worked out once, when the order arrives (or when a modify turns an order into a market order), and stays fixed during the sweep. A limit that moved each time a level emptied would walk through the whole book and protect nothing.
* It is clamped at the largest or smallest `Price` instead of overflowing. The check compares the best price with `max() - band` (or `min() + band`), which cannot overflow because the band is never negative.
* What is left is cancelled, as for every market order. The end reason tells why it stopped: `ProtectionLimit` when the other side still has orders after matching (they were beyond the limit), `NoLiquidity` when it ran out.
* A market `FOK` checks only what lies within the limit, and a modify to a market order is protected the same way. A limit order is not affected: its own price is its limit.
* Example: a band of 10 and the same three sells. The limit is 18745 + 10 = 18755, so the 50 at 18760 are beyond it:

| seq | Event | Details |
|---|---|---|
| 4 | `OrderAccepted` | buy 100, `Market`, no price, `GTC` |
| 5–8 | `Trade`, `OrderRemoved` (twice) | 60 @ 18745, then 30 @ 18750 |
| 9 | `OrderEnded` | 10 unfilled, `ProtectionLimit`, `last = true` |

* With only the first two sells in the book, the same order takes 90 and ends with `NoLiquidity`: nothing was left beyond the limit.

## Time in force

* `time_in_force` says how long an order may wait for a match. A request that does not set it is `GFD`, as at most venues (FIX reads a missing time in force as Day). So an order nobody gave a lifetime ends with the trading day, instead of resting for days without anyone meaning it to.

| `TimeInForce` | What happens to the order |
|---|---|
| `GTC` (good till cancelled) | trades what it can; the rest rests until it trades or is cancelled |
| `GFD` (good for day) | as `GTC`, but the rest expires at the end of the trading day |
| `GTD` (good till date) | as `GTC`, but the rest expires at the end of its `expire_date` |
| `IOC` (immediate or cancel) | trades what it can right now; the rest is cancelled and never rests |
| `FOK` (fill or kill) | trades all of it right now, or nothing at all |

* An IOC or FOK with something left is not rejected: the request was valid, so it was accepted, and it ends with `OrderEnded`. The result is `Cancelled`, and its id is free again.
* The end reason names the cause and `unfilled_qty` gives the amount: `NoLiquidity` when an IOC finds nothing more within its limit (or a market order finds the other side empty), `InsufficientQty` when a FOK finds too little within its limit and trades nothing, `ProtectionLimit` when a market order stops at the book's protection limit with orders left beyond it, `SelfMatch` when the order was stopped by its own firm's order (see "Self-match prevention").
* Only `GTC`, `GFD` and `GTD` limit orders rest. A resting `Order` keeps its time in force and expire date, and has no order-type field (see `book.md`). Expiry itself is described in "The end of the trading day" in `book.md`.

### The expire date

* `OrderRequest` has an `expire_date`, a `MarketDate` (see `core.md`), which is `no_market_date` unless the order is `GTD`. It is a date, not a time: a `GTD` order lives until the end of that trading day.
* Three checks keep the date and the time in force in agreement, after the request's other checks and in this order: a `GTD` request without a date is refused (`MissingExpireDate`); a date on any other time in force is refused (`DateWithoutGtd`); a `GTD` date that is not a real date, like 30 February, is refused (`InvalidExpireDate`). The first comes before the third, so an empty date reads as missing, not invalid.
* The book does not check that a date is in the future: it has no clock. That is the exchange's check, before the request reaches the book.
* `OrderAccepted` reports the date with the rest of the request.

### The FOK check

* Before any trade, `can_fill(side, limit, needed, owner, group, mode)` asks whether the taker could trade all of `needed` at prices equal to or better than `limit`. The check comes first because a trade cannot be taken back: its events have already gone out.
* It walks the other side's levels best first, using each level's total (its depth), and stops at the first price beyond the limit. It counts down: it returns true as soon as a level covers what is still needed, and only then subtracts, so `needed` never goes below zero (a `Qty` is never negative).
* With a self-match mode it counts order by order instead of by level total, and under pro-rata it looks at the whole level first (see "A FOK with a self-match mode").
* It only reads the book, so a FOK that is killed leaves every resting order as it was.
* Example: sells of 60 @ 18745, 30 @ 18750 and 50 @ 18760 rest in the book (sequence numbers 1 to 3). A buy of 100 @ 18750 arrives as a FOK. Within its limit there are 60 + 30 = 90; the 50 at 18760 are beyond it:

| seq | Event | Details |
|---|---|---|
| 4 | `OrderAccepted` | buy 100 @ 18750, `FOK` |
| 5 | `OrderEnded` | 100 unfilled, `InsufficientQty`, `last = true` |

* The same order as an IOC takes the 90 and cancels the other 10:

| seq | Event | Details |
|---|---|---|
| 4 | `OrderAccepted` | buy 100 @ 18750, `IOC` |
| 5–8 | `Trade`, `OrderRemoved` (twice) | 60 @ 18745, then 30 @ 18750 |
| 9 | `OrderEnded` | 10 unfilled, `NoLiquidity`, `last = true` |

## Self-match prevention

* A firm can have orders on both sides of the book, sent by different traders or programs. When a new order would trade with a resting order of the same firm, nothing really changes hands, but the trade adds false volume to the market. Self-match prevention stops that trade.
* The taker's request says what to do instead, in `self_match`:

| `SelfMatchMode` | The resting order | The taker |
|---|---|---|
| `CancelNewest` | untouched | what is left of it is cancelled |
| `CancelOldest` | removed | carries on matching; its rest may rest |
| `CancelBoth` | removed | what is left of it is cancelled |
| `Decrement` | loses the smaller of the two quantities, and is removed if that is all of it | loses the same quantity, and carries on if something is left |

* Only the taker's mode counts. The resting order may have been sent with another one, but the book does not store it.
* `self_match` is optional. When it is empty, the book's default applies: `BookConfig::self_match_default`, set by whoever runs the venue. When that is empty too, there is no prevention and the two orders trade. `self_match_mode(requested)` makes that choice in one place, for both `submit_order` and `modify_order`.
* A modify that crosses makes its order the taker, so `ModifyRequest` has a `self_match` too. The order's earlier mode is not remembered: each request states its own or gets the default.
* No event carries the mode or the group, for the same reason as the owner (see "Owners" in `book.md`): the gateway knows what each request asked for.

### Which orders are the same firm's

* `is_self_match` compares the resting order with the taker: the same owner and, when both name a group, the same group.
* `SelfMatchGroup` lets one firm split its orders, for example between two desks that decide on their own and may trade with each other. An order that names no group (`no_self_match_group`) counts as its firm's own against every group.
* A feed's orders have no owner and a taker always has one, so a feed's order is never a self-match.

### When it is checked

* The check is made order by order, when the taker reaches a resting order: after the limit check (an order beyond the limit would not trade anyway) and before the trade. Trades made before that point stand.
* Under pro-rata it is made once per level instead, before the level is shared (see "Self-match under pro-rata").
* Example: sells of 30 @ 18745 (#1, another firm), 40 @ 18745 (#2, the taker's own firm) and 50 @ 18746 (#3, another firm) rest in the book (sequence numbers 1 to 3). A buy of 100 @ 18746 (#10) arrives with `CancelNewest`. It trades with #1, reaches #2 and stops; #2 and #3 are untouched:

| seq | Event | Details |
|---|---|---|
| 4 | `OrderAccepted` | #10, buy 100 @ 18746 |
| 5–6 | `Trade`, `OrderRemoved` | 30 @ 18745 with #1 |
| 7 | `OrderEnded` | #10, 70 unfilled, `SelfMatch`, `last = true` |

* The same order with `CancelOldest` removes #2, trades with #3 and rests its last 20:

| seq | Event | Details |
|---|---|---|
| 4 | `OrderAccepted` | #10, buy 100 @ 18746 |
| 5–6 | `Trade`, `OrderRemoved` | 30 @ 18745 with #1 |
| 7 | `OrderRemoved` | #2, 40 @ 18745, `SelfMatch` |
| 8–9 | `Trade`, `OrderRemoved` | 50 @ 18746 with #3 |
| 10 | `OrderAdded` | #10, 20 @ 18746, `last = true` |

* A taker that is stopped never rests, even a `GTC` limit order: it reached its own firm's order, so its price crosses that order, and resting it could leave the book crossed. It ends with `OrderEnded` (reason `SelfMatch`), and the result is `Cancelled`.

### A decrement is not a trade

* `Decrement` cuts both orders by the smaller of the two quantities, without a `Trade`. The open quantity goes down and `executed_qty` does not, so each order's total goes down too, the same as a reduction (see "Three quantities of an order").
* So what the taker traded is no longer "what it started with minus what is left". Example: two buys of 100 each meet a sell of 40, and both have 60 left:

| | The sell is another firm's | The sell is its own firm's (`Decrement`) |
|---|---|---|
| left | 60 | 60 |
| traded | 40 | 0 |
| result | `PartiallyFilled` | `Rested` |

* `match_orders` therefore counts what trades as it happens, and returns it with what is left and whether a self-match stopped the taker, in a `MatchOutcome { remaining_qty, traded_qty, self_match_stop }`. The order's `executed_qty` and the result are worked out from `traded_qty`, never by subtraction.
* A decrement can use up the taker. Example: a buy of 25 meets its own firm's sell of 40. The sell keeps its place with 15, and nothing is left of the buy:

| seq | Event | Details |
|---|---|---|
| 2 | `OrderAccepted` | buy 25 @ 18745 |
| 3 | `OrderReduced` | the sell, 15 left, by 25, `SelfMatch` |
| 4 | `OrderEnded` | 0 unfilled, `SelfMatch`, `last = true` |

* Nothing traded, so the buy is `Cancelled`, not `Filled`. That is why `self_match_stop` is checked before asking whether anything is left.
* A modify sent after a decrement still gives the new total. If the trader repeats the old total, the quantity that was cut is asked for again, and the order loses its place, because that is a larger quantity.

### A FOK with a self-match mode

* A FOK must trade in full or not at all, so `can_fill` has to predict what matching will do with the firm's own orders. With a mode it walks order by order, because a level's total does not say how much of it is the firm's own:
  * `CancelOldest`: the firm's own orders are skipped, because matching would remove them and carry on.
  * The other three modes: the count stops at the firm's first own order, at any price, because the taker would be stopped or cut there.
  * Under pro-rata, the whole level is read before deciding: an own order anywhere in it, under any mode but `CancelOldest`, means nobody at that level would trade, so nothing there counts, not even the orders ahead of it. Under `CancelOldest` only the other firms' orders count, as above.
* Example: sells of 30 (another firm), 40 (the taker's own firm) and 50 (another firm) rest at 18745, in that order. A FOK buy of 60 @ 18745 arrives:

| Mode | What counts | The FOK |
|---|---|---|
| none | 30 + 40 + 50 = 120 | fills |
| `CancelOldest` | 30 + 50 = 80 | fills, and the 40 is removed |
| `CancelNewest`, `CancelBoth`, `Decrement` | 30 | is killed (`InsufficientQty`); the book is untouched |

* The same book under pro-rata changes only the last row: nothing counts, because the 40 is somewhere in the level. Here the FOK is killed either way; it differs from time priority when the orders ahead of the firm's own would have been enough (a FOK of 20 fills under time priority and is killed under pro-rata).

## `submit_order` step by step

* **Check** the request: an id of `no_order_id`, an owner of `no_owner`, a side of `Side::None`, zero quantity, a quantity above `max_order_qty`, an id that is already in the book, a limit order without a price, a market order with one, and an expire date that does not fit the time in force are refused. A refused request sends only `OrderRejected` and changes nothing; every check runs before anything is changed, so a request never trades and is then rejected.
* **Accept**: `OrderAccepted` reports the whole request as it was sent, with its order type and time in force.
* **Work out the limit**: a limit order's own price, or a market order's protection limit (empty when the book has no band).
* **Work out the self-match mode**: the request's own, or the book's default, or none.
* **Check a FOK**: if `can_fill` says the book cannot fill it, the order ends here (`OrderEnded`, reason `InsufficientQty`) and nothing trades.
* **Match**: `match_orders` trades the request against the other side, up to that limit, and returns what is left, what traded, and whether a self-match stopped it.
* **Stopped by a self-match**: what is left is cancelled (`OrderEnded`, reason `SelfMatch`), whatever the order type or time in force. This comes before the next step, because a decrement can stop the taker with nothing left, and that is not a fill.
* **Rest or end**: if something is left, an IOC's or a market order's rest is cancelled (`OrderEnded`, reason `NoLiquidity`, or `ProtectionLimit` for a market order stopped at its limit), and any other order's rest is added to the book (`OrderAdded`), with what already traded as its `executed_qty`; if nothing is left, the order ends without ever resting (`OrderEnded`, reason `Filled`).

| Result | When |
|---|---|
| `Rested` | nothing traded; the order rests (whole, unless a decrement cut it) |
| `PartiallyFilled` | some traded, the rest rests |
| `Filled` | all of it traded; nothing rests |
| `Cancelled` | an IOC or a market order with something left, a FOK the book could not fill, or an order stopped by a self-match; what did not trade is cancelled |
| `InvalidOrderId`, `InvalidOwnerId`, `InvalidSide`, `DuplicateOrderId`, `ZeroQuantity`, `QuantityTooLarge`, `MarketWithPrice`, `MissingPrice`, `MissingExpireDate`, `DateWithoutGtd`, `InvalidExpireDate` | refused before any change |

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

* `match_orders` is one loop. Each pass looks at the front order of the other side's best level and stops if there is none or its price is beyond the taker's limit. Then it hands the pass to one step, chosen by the book's `match_rule`, and takes back what that pass did (`MatchOutcome`). It ends when nothing is left of the taker, or when a self-match stops it.
* `step_fifo` (time priority) trades the smaller of the two quantities with the front order, and then removes or partly fills it. When that order is the taker's own firm's and a mode applies, it follows the mode instead of trading (see "Self-match prevention").
* `step_pro_rata` deals with the whole level at once (see "Pro-rata").
* They reach storage only through private operations:

| Operation | What it does |
|---|---|
| `best_front(side)` | a copy of the front order of that side's best level, or nothing if the side is empty |
| `trade_resting(order, fill, taker, side)` | one trade: sends the `Trade` at the order's price, then removes the order if `fill` uses it up (`OrderRemoved`, `Filled`), or partly fills it so it keeps its place (`OrderReduced`, `Filled`) |
| `remove_self_match(order)` | removes the order without a trade (`OrderRemoved`, `SelfMatch`) |
| `reduce_self_match(order, by)` | cuts the order by `by` without a trade, so its `executed_qty` stays, and it keeps its place (`OrderReduced`, `SelfMatch`; used by `Decrement`) |
| `insert_resting(order)` | puts an order at the back of its level (used for the remainder) |

* The three in the middle take the iterator of the order they change, and send its event themselves, so each kind of change is written once for both rules. A step gets the iterator from the level at the start of its pass: the front order under time priority, or any order of the level under pro-rata.
* Removing an order makes its iterator invalid, and removing the last order of a level erases the level too. So a step uses an iterator only until its order changes, and never comes back to a level it may have emptied: each pass gets the best level afresh with `best_front`, and when a level empties, it simply lands on the next one.
* `trade_resting` is the one place a trade is recorded. It hands a partly filled order to `partial_fill_resting`, the helper that counts every fill (see `book.md`), and it asserts that `fill` is above zero and no more than the order's open quantity.
* It is a loop, not a function calling itself once per maker: a sweep through 100,000 orders would otherwise go 100,000 calls deep.
* Each event is built from the order the change returned, so a reduced maker reports what it has left.

## Pro-rata

* Under time priority, the oldest order at a price takes everything until it is filled, so being first in the queue is all that matters. Under pro-rata, every order at the best price gets a part of each incoming order, in proportion to its size, so a large order is not shut out by a small one that came first.
* It is a book setting, fixed when the book is built: `OrderBook(listener, BookConfig{.match_rule = MatchRule::ProRata, .pro_rata_minimum = Qty{2}})`. `match_rule` is `MatchRule::Fifo` by default; `pro_rata_minimum` is 1 by default.

### How a level is shared

* For each order at the level: share = its open quantity × the incoming quantity / the level's total, rounded down. A share under `pro_rata_minimum` becomes 0, so nobody is sent a trade too small to be worth it. A minimum of 0 behaves like 1, because a share under 1 is already 0.
* Rounding down leaves a few lots over. They go to the oldest orders first, with no minimum, each order up to what it has open. So the shares always add up to the incoming quantity, and time still decides the leftovers.
* An incoming order at least as large as the level fills every order whole: there is nothing to share.
* `share_pro_rata(allocations, incoming, minimum)` does only this arithmetic, on a list of `Allocation { open, share }` entries, oldest first. It knows nothing about the book, so it is tested on plain numbers. Open quantity × incoming quantity can be too big for 64 bits, so the product is worked out in 128 bits.
* Example: sells of 10 (A), 25 (B) and 5 (C) rest at 10000, in that order (sequence numbers 1 to 3). A buy of 12 @ 10000 arrives. The level's total is 40, so the shares are 10 × 12 / 40 = 3, 25 × 12 / 40 = 7 and 5 × 12 / 40 = 1, which add up to 11; the 1 left goes to A, the oldest. A trades 4, B 7, C 1:

| seq | Event | Details |
|---|---|---|
| 4 | `OrderAccepted` | buy 12 @ 10000 |
| 5–6 | `Trade`, `OrderReduced` | A, 4 @ 10000; 6 left |
| 7–8 | `Trade`, `OrderReduced` | B, 7 @ 10000; 18 left |
| 9–10 | `Trade`, `OrderReduced` | C, 1 @ 10000; 4 left |
| 11 | `OrderEnded` | 0 left, `Filled`, `last = true` |

* With `pro_rata_minimum = 2`, C's share of 1 becomes 0 and the 2 left go to A: A trades 5, B 7, and C gets no event at all.
* Each order with a share gets one `Trade`, in queue order, followed by its own change, the same pair as in a sweep. Its rounded share and any leftover go out as one trade. Every order keeps its place, so a later leftover still goes to the oldest.
* Only the sharing changes. The price walk, the limit, IOC, FOK and market orders, and how the taker rests or ends, are the same as under time priority. A taker larger than the level fills it whole and moves to the next price, where the next level is shared on its own.
* `queue_ahead` still gives what rests ahead of an order at its price, but under pro-rata that is only its place, which decides the leftovers. It no longer tells how much must trade before the order does.

### Trading a whole level

* A full fill erases its order, and the last one erases the level. So `step_pro_rata` works out every share before the first trade, and then trades from its own lists, never walking the level again.
* It fills two lists in one read of the level: `allocations_` (open quantity and share) and `makers_` (the order's iterator, at the same index). The shares are worked out, and each order whose share is above 0 trades through `trade_resting`. Each stored iterator is used once, for its own order, and a trade can only erase that order, so the others stay valid.
* The two lists are members of the book, reused for every level: they are cleared, not freed, so after the first few levels matching allocates no memory. Between matches they may still hold iterators to orders that are gone; nothing reads them before the next clear.

### Self-match under pro-rata

* Under pro-rata, any order at the level could get a share, so every own order at the level counts, even one whose share would be 0, and even one behind orders that would cover the taker. The check is made once per level, before sharing:

| `SelfMatchMode` | At that level |
|---|---|
| `CancelNewest` | nobody trades; what is left of the taker is cancelled |
| `CancelOldest` | every own order is removed; the other orders share the taker |
| `CancelBoth` | nobody trades; the oldest own order and what is left of the taker are cancelled; other own orders stay |
| `Decrement` | own orders and the taker shrink by the same quantity, oldest own order first, until one side is used up; a taker with something left is shared among the other orders |

* `step_pro_rata` keeps the own orders' iterators in `makers_` (it is free at that point), acts on them, and returns with nothing traded. Removing orders can erase the level, so it does not share in the same pass: `match_orders` calls again, gets the best level afresh, finds no own order there any more, and shares. Trades at earlier levels stand.
* Example: sells of 100 (A, another firm), 200 (B, another firm) and 50 (M, the taker's own firm) rest at 10000, in that order (sequence numbers 1 to 3). A buy of 200 @ 10000 arrives:

| Mode | Events after `OrderAccepted` | Result |
|---|---|---|
| none | trades: A 58, B 114, M 28 (floors 57, 114, 28; the 1 left to A) | `Filled` |
| `CancelNewest` | `OrderEnded`, 200 unfilled, `SelfMatch` | `Cancelled` |
| `CancelOldest` | `OrderRemoved` M (`SelfMatch`); trades: A 67, B 133 (200 over 100 and 200: 66 and 133, the 1 left to A) | `Filled` |
| `CancelBoth` | `OrderRemoved` M (`SelfMatch`); `OrderEnded`, 200 unfilled, `SelfMatch` | `Cancelled` |
| `Decrement` | `OrderRemoved` M (`SelfMatch`, all 50 cut); trades: A 50, B 100 (150 over 100 and 200) | `Filled` |

* Under time priority, the same buy with `CancelNewest` trades 100 with A and 100 with B and never reaches M. Under pro-rata, M would have got a share, so nobody at the level trades.

## Three quantities of an order

* Every order has three quantities, which always fit together: **total = executed + open**.
  * `open_qty`: what still waits in the book.
  * `executed_qty`: what has traded so far.
  * total: what the trader wants to trade in all.
* The book stores `open_qty` and `executed_qty` in each `Order`; the total is never stored, because it is always their sum.
* A trade moves quantity from open to executed. A reduction, a self-match decrement or a cancel only lowers the open quantity, because nothing traded, so the total goes down with it.
* A trader speaks in totals (`OrderRequest::total_qty`, `ModifyRequest::total_qty`); the book stores what is open. Most of the arithmetic in this note converts between the two.

## A trader's modify

* `modify_order(const ModifyRequest&)` is the trader's way to change a resting order. `ModifyRequest` holds `{ id, owner, order_type, price, total_qty, arrival_time, self_match }`. It has no side, because an order cannot change sides.
* Its quantity is the order's new **total**, not its new open quantity. What has already traded counts against it, so new open = new total − executed.
* Why a total: the trader's view of the order is always a little old. Between seeing the order and the modify arriving, other traders can trade against it. A total is the trader's intent ("sell 7 in all"), and it stays true however much traded in the meantime; an open quantity worked out from an old picture does not.
* Example: a sell of 10 rests. A buyer takes 4, so 6 are open. The trader, not yet aware of the fill, sends a modify to 7:
  * as a total: 7 − 4 executed = 3 open. The trader sells 7 in all, as intended.
  * as an open quantity it would have left 7 open, on top of the 4 sold: 11 in all, which the trader never wanted.
* The same rule read as a change: the modify moves the order by the difference between the new total and the old one. 10 → 7 is 3 fewer, so 6 open becomes 3. Both readings give the same answer every time, because the old total is the old executed plus the old open.
* When the new total is at or below what has already traded, everything the trader wanted has traded: the rest of the order is cancelled.
* A modify never changes the time in force or the expire date: the order keeps both, whether it keeps its place or loses it. To change them, the trader cancels the order and submits a new one, with a new id and a new place in the queue. The self-match group is kept in the same way.
* A total of 0 is still refused (`ZeroQuantity`), not taken as a cancel. Venues differ here: Nasdaq OUCH reads a 0 as "cancel what is left". This book has `cancel_order` for that, so a 0 is treated as a mistake.

### A modify to a market order

* A trader whose order is resting can turn it into a market order: "take what is there now", in one message instead of a cancel and a new order. A resting order is always a limit order, so this is the only change of type.
* `order_type` and `price` follow the same rules as in `submit_order`: a market modify carries no price, a limit modify must carry one, and `MarketWithPrice` and `MissingPrice` refuse the rest.
* It always loses priority: it has no price, and no price is never the same price as the one the order rests at. So it is never `Unchanged` or `KeptPriority`, even with a smaller quantity.
* It leaves its queue (`OrderRemoved`, reason `Modified`), trades up to its protection limit (none when the book has no band), and never rests again: what is left is cancelled (`OrderEnded`, reason `ProtectionLimit` if it stopped at its limit, `NoLiquidity` if the other side ran out), and the result is `Cancelled`.
* What has already traded still counts: a new total at or below it cancels the order without trading, as for a limit modify.
* Example: sells of 60 @ 18745 and 30 @ 18750 rest in the book, and a buy of 100 @ 18740 (order A, sequence numbers 1 to 3). A modifies to a market buy of 70:

| seq | Event | Details |
|---|---|---|
| 4 | `OrderModified` | A, `Market`, no price, 70 open |
| 5 | `OrderRemoved` | A leaves 18740 with 100 open, reason `Modified` |
| 6–7 | `Trade`, `OrderRemoved` | 60 @ 18745 |
| 8–9 | `Trade`, `OrderReduced` | 10 @ 18750; that sell keeps its place with 20 |
| 10 | `OrderEnded` | 0 unfilled, `Filled`, `last = true` |

### `modify_order` step by step

* **Check**: an owner of `no_owner`, an unknown id or another firm's order (both answered `UnknownOrderId`, see "Owners" in `book.md`), a total of 0, a total above `max_order_qty`, a limit modify without a price and a market modify with one are refused, with only `OrderRejected` sent.
* **Work out** the new open quantity: new total − executed, or 0 when the total is at or below what traded.
* **Report**: every accepted modify sends `OrderModified` first, with the new order type, the new price (none for a market modify) and the new open quantity. When nothing changes it is also the last event.
* Then one of:
  * **Nothing changes** (same price, same open quantity): `OrderModified` alone, `last = true`.
  * **Cancelled** (new open is 0): `OrderRemoved` (reason `Modified`) with what was still open. It never trades, even at a price that would cross.
  * **Keeps priority** (same price, smaller open quantity): `OrderReduced` (reason `Modified`). Its place and arrival time stay.
  * **Loses priority** (a new price or a larger open quantity): `OrderRemoved` (reason `Modified`), then the order meets the book as a taker with its new open quantity, through the same `match_orders` as `submit_order`. Whatever is left of a limit modify rests at the new price with the request's arrival time (`OrderAdded`), behind the orders already there; what is left of a market modify is cancelled (`OrderEnded`, reason `NoLiquidity` or `ProtectionLimit`); if nothing is left, the order ends (`OrderEnded`, reason `Filled`). If a self-match stops it, what is left is cancelled (`OrderEnded`, reason `SelfMatch`), as in `submit_order`.
* An order that rests again keeps its count: its `executed_qty` is the old count plus what traded during the modify.

| Result | When |
|---|---|
| `Unchanged` | same price and same open quantity; nothing changes |
| `KeptPriority` | same price, smaller open quantity; the order keeps its place |
| `LostPriority` | a new price or a larger open quantity; nothing traded, the order rests at the back |
| `PartiallyFilled` | it lost priority, crossed and traded some; the rest rests |
| `Filled` | it lost priority, crossed and traded all of it; nothing rests |
| `Cancelled` | the new total is at or below what already traded, a market modify found too little to trade, or a self-match stopped the order; the rest is cancelled |
| `InvalidOwnerId`, `UnknownOrderId`, `ZeroQuantity`, `QuantityTooLarge`, `MarketWithPrice`, `MissingPrice` | refused before any change |

* Only `Unchanged` and `KeptPriority` keep the order's place in the queue.
* A modify that changes nothing sends only its `OrderModified` (with `last = true`) and keeps the order's place. Cboe has made such a modify lose priority since 2023 (BOE specification, revision 2.11.52); here it keeps it, because nothing about the order changed.

### The events of a crossing modify

* Example: a buy of 50 @ 18742 (order A) and a sell of 30 @ 18745 (order B) rest in the book. Nothing has traded yet. A modifies to 50 @ 18745:

| seq | Event | Details |
|---|---|---|
| 3 | `OrderModified` | A, buy 50 open @ 18745 |
| 4 | `OrderRemoved` | A, 50 @ 18742, `Modified` |
| 5 | `Trade` | maker B, taker A, 30 @ 18745 |
| 6 | `OrderRemoved` | B, 30 @ 18745, `Filled` |
| 7 | `OrderAdded` | A, 20 @ 18745, `last = true` |

* The result is `PartiallyFilled`, and A rests with 20 open and 30 executed.
* `OrderModified` comes first so that a listener facing the trader knows the removal that follows belongs to a modify, not a cancel.

## Executions reported by a feed

* `apply_execute(id, fill_qty, trade_id, price, printable)` copies a feed's report that part or all of a resting order traded. The book does not match: the trade already happened at the venue, and the feed reports it.
* One call serves both kinds of execution a feed reports: with no `price`, the trade happened at the order's own price; with a `price`, at that price.
* It sends the same pair of events a maker gets in a sweep: a `Trade`, then `OrderReduced` or `OrderRemoved` (reason `Filled`). The taker is unknown to a feed, so `taker_id` is `no_order_id`; the aggressor is the side opposite the resting order.
* A non-printable execution sends no `Trade`, only the book change: its shares are reported later as one combined print, so sending a `Trade` now would count them twice.
* It takes at most what rests. A feed that reports more has overstated the execution: the order is removed, the events report what really traded, and the result is `Overfilled` instead of `Filled`, so a bad feed does not go unnoticed. It is a normal result, not a rejection, because the book did change.
* A partial execution adds the traded quantity to the order's `executed_qty`, like a fill in a sweep.

| Result | When |
|---|---|
| `PartiallyFilled` | part of the order traded; the rest keeps its place |
| `Filled` | the whole order traded and left the book |
| `Overfilled` | the feed reported more than rested; the order left the book |
| `UnknownOrderId`, `ZeroQuantity` | refused before any change |

## A crossed book

* A book is crossed when its best bid is at or above its best ask (equal counts too: those two orders should have traded). `is_crossed()` reports it.
* It is separate from `check_invariants()`. A broken structure is always a bug, but a crossed book is a market state: a feed can leave the book crossed for a moment in the middle of a group of messages. So a book built from a feed is checked only at the end of a group, and `apply_add` can build a crossed book on purpose in tests.
* A book used for matching is never crossed after a `submit_order` or a `modify_order`. Debug builds check this with an `assert` on every way out of both that can leave the book changed by matching.

## Alternatives considered

* Matching written inside `submit_order`: fine for one entry point, but any other call that may trade would need its own copy, so the loop is a separate function.
* The loop reading the level maps directly: shorter, but tied to this storage. Written over a few small operations, the same loop works for any storage that provides them.
* The loop keeping an iterator from one pass to the next: one lookup fewer, but an iterator becomes invalid once its order or level is erased. Each pass gets the best level afresh instead.
* `modify_order` calling `submit_order` for an order that loses priority: shorter, but `submit_order` sends `OrderAccepted` and refuses an id that is in the book, so it would report a modify as a new order. Both share `match_orders` instead, and each rests or ends the order itself.
* A modify's quantity as the new open quantity: simpler to read, but a fill on the way can make the trader trade more than they ever asked for.
* A modify that sends the change itself ("3 fewer"): also safe against fills on the way, but sending it twice applies it twice, while a total sent twice is still the same total.
* A FOK that trades and then undoes its trades if it falls short: no separate check, but the events of those trades have already gone out, and every maker it touched must be put back.
* A FOK the book cannot fill answered with `OrderRejected`: one event fewer, but the request was valid, and a rejection means a bad request.
* `can_fill` adding up every level within the limit and then comparing: simpler, but it reads every level even when the first one is enough.
* `can_fill` and `match_orders` taking the whole request: but they need only the side, the limit, the quantity and what decides a self-match (and `match_orders` the id), and a modify's taker is not a request: its quantity is what is open, not a total. Taking just those values shows what each reads.
* A special price meaning "market" (0, or the largest price): no optional needed, but 0 is a real price for some instruments, and a forgotten price would quietly become a market order.
* The optional price alone, with no type field: one field fewer, but a limit order whose price was forgotten would sweep the book instead of being refused.
* A separate call for market orders: no type field, but two entry points that must check, accept and end orders the same way.
* A market order with something left resting in the book: it has no price to rest at, so its rest is cancelled, whatever its time in force.
* A protection limit carried by each order (CppTrader's slippage): but venues set it, not traders, so it is a book setting.
* The limit measured from the order's own side (Eurex): it needs a fallback when that side is empty, while the best opposite price is the price the order trades against first (CME, Cboe).
* A limit worked out again as levels empty: it would move with the sweep and stop nothing.
* The band as a `Price`: a distance would pass as a price level. As a plain integer, it would mix with any number.
* `GTC` as the default time in force: an order nobody gave a lifetime would rest for good. `GFD` ends it with the day.
* The expire date as `std::optional`: its flag only repeats "is it `GTD`", and it does not fit in `OrderAccepted` (see `core.md`).
* A modify that changes the time in force or the expire date: it only helps an order keep its place across days, and the venues that allow it differ on whether a longer date keeps the place. Cancel and submit does the same with no new rules.
* Expiry by a clock inside the book: a replay would expire orders at different points each time it runs. The caller names the date instead.
* A list of deadlines checked on every call: right for orders that expire during the day, but for one end-of-day call it adds work to every add, cancel and fill.
* A separate "unknown" time in force for a feed's orders: nothing in the book would treat it differently from `GTC`.
* The band checked at each call site before working out the limit: it reads as "only with a band", but the rule would be written in both `submit_order` and `modify_order`, and the helper would break if called without one.
* Self-match prevention always on: no firm could trade with itself by mistake, but venues leave the choice open, so the mode is optional and the venue sets the default.
* Rejecting the whole incoming order when it would reach its own firm's order: simpler to report, but it also gives up the trades with other firms that come first in the queue.
* A decrement that cuts only the open quantity and keeps the total: the trader's total stays as sent, but the book must store the prevented quantity in every order, or a later modify would bring it back.
* Working out what traded by subtraction: no extra count, but it is wrong as soon as a decrement cuts the taker.
* `can_fill` always walking the orders: one path instead of two, but a FOK without a mode would read every order where one total per level is enough.
* The share worked out inside the book, reading the level directly: one function fewer, but the arithmetic could then only be tested through whole orders and events. On plain numbers it is tested on its own.
* The pro-rata trades walking the level beside the list of shares: no second list, but a full fill can erase the level, and the walk must then never compare with the level's end. Each share keeps its order's iterator beside it instead.
* Order ids in that list instead of iterators: a stale id fails a lookup instead of pointing at freed memory, but every trade pays for a lookup, and no order is erased between filling the list and trading.
* Leftovers to the largest share, or shares rounded up: some venues do one or the other. Rounding down and giving the rest to the oldest keeps time as the tie-break, as it is under time priority.
* Self-match under pro-rata checked only for own orders that would get a share: fewer orders cancelled, but whether an order gets a share depends on how the others round, and the venues that check per level count every own order that could have traded.
* Under pro-rata, applying a self-match mode and sharing in the same pass: one read of the level fewer, but a removal can erase the level, and the pass would then have to find the next one itself. Returning and letting `match_orders` call again reuses the loop's own checks.
* Under pro-rata, `CancelBoth` removing every own order at the level: but no venue found does that; the one that writes the rule down cancels only the first own order and the incoming one.

## References

- Donadio, S., Ghosh, S., & Rossier, R. (2022). *Developing High-Frequency Trading Systems*. Packt.
- Ghosh, S. (2023). *Building Low Latency Applications with C++*. Packt. https://github.com/PacktPublishing/Building-Low-Latency-Applications-with-CPP
- CME Group. *CME Globex Matching Algorithm Steps*. https://cmegroupclientsite.atlassian.net/wiki/spaces/EPICSANDBOX/pages/457218521
- CME Group. *Supported Matching Algorithms*. https://cmegroupclientsite.atlassian.net/wiki/spaces/EPICSANDBOX/pages/457218479
- CME Group. *Globex Self-Match Prevention*. https://cmegroupclientsite.atlassian.net/wiki/spaces/EPICSANDBOX/pages/457640025
- CME Group. *Order Functionalities*. https://cmegroupclientsite.atlassian.net/wiki/spaces/EPICSANDBOX/pages/457414497/Order+Functionalities
- CME Group. *Order Qualifiers*. https://cmegroupclientsite.atlassian.net/wiki/spaces/EPICSANDBOX/pages/457574357
- Eurex. *T7 Release 15.0 Functional Reference, Part 1*.
- NYSE. *Rule 7.31, Orders and Modifiers* (self-trade prevention).
- Nasdaq. *OUCH 5.0 Specification*. https://www.nasdaqtrader.com/content/technicalsupport/specifications/TradingProducts/OUCH5.0.pdf
- Nasdaq. *TotalView-ITCH 5.0 Specification*. https://www.nasdaqtrader.com/content/technicalsupport/specifications/dataproducts/NQTVITCHSpecification.pdf
- Cboe. *Cboe Titanium U.S. Options BOE Specification*. https://www.cboe.com/document/tech-spec/content/technical-specifications/cboe-titanium-u.s.-options-boe-specification
- Binance. *Self Trade Prevention (STP) FAQ*. https://developers.binance.com/docs/binance-spot-api-docs/faqs/stp_faq
- Databento. *Constructing a limit order book*. https://databento.com/docs/examples/order-book/limit-order-book
- exchange-core. https://github.com/exchange-core/exchange-core
- Liquibook. https://github.com/enewhuis/liquibook
- CppTrader. https://github.com/chronoxor/CppTrader
