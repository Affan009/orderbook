# Book events

## What the book reports

* After every call that changes it, the book reports what changed as events, sent to one listener. The caller still gets the call's result enum (for example `CancelResult::Cancelled`); the listener gets the facts of what changed.
* Events describe changes to the book, not the calls that caused them: a modify that loses its place is reported as a removal and then an addition in this exact order.
* Everything a listener needs is in the event, so it never has to query the book again.
* `BookCleared` is a book change too: a listener that keeps its own copy of the book (a depth mirror) empties it.
* Besides book changes there are two other kinds: a `Trade`, and lifecycle events (`OrderAccepted`, `OrderModified`, `OrderEnded`), which describe what happened to a trader's order rather than to the book. A depth mirror reads only the book changes.
* Each quantity field is named after what it holds: `open_qty` is what is (or was) open in the book, `total_qty` is what the trader asked for in all, and `unfilled_qty` is what was still open when an order ended (see "Three quantities of an order" in `matching.md`).

## Book changes

| Event | Sent when | Fields |
|---|---|---|
| `OrderAdded` | an order joins the book: `apply_add`, what is left of a submit or a crossing modify, and the second half of a modify that loses its place or of a replace | `seq, id, side, price, open_qty, last` |
| `OrderReduced` | an order's open quantity goes down and it keeps its place: a partial `apply_reduce`, a modify to a smaller quantity at the same price, a partial fill, or a self-match decrement | `seq, id, side, price, open_qty, by, reason, last`: `open_qty` is what remains after the cut, `by` is what was taken off |
| `OrderRemoved` | an order leaves the book: `cancel_order` or `apply_cancel`, an `apply_reduce` that takes all of it, a maker or an execution that uses it up, a modify that cancels it, the first half of a modify that loses its place or of a replace, `expire_orders` for each order it expires, and a self-match that removes the resting order | `seq, id, side, price, open_qty, reason, last`: `open_qty` is what was still open when it left |
| `OrderRejected` | at every place and inside every operation, where validity is violated | `seq, operation, id, reason, last` |
| `BookCleared` | `apply_clear` empties the book, even when it was already empty | `seq, last`: one event for the whole book, with `last = true`; no `OrderRemoved` is sent per order |

## Trades and lifecycle events

| Event | Sent when | Fields |
|---|---|---|
| `Trade` | two orders trade: a taker with one maker, during `submit_order` or a crossing `modify_order`; or a feed's printable execution, in `apply_execute` | `seq, trade_id, maker_id, taker_id, price, qty, aggressor, last`: `price` is the price the trade happened at, `aggressor` is the taker's side |
| `OrderAccepted` | `submit_order` accepts a request, before any matching | `seq, id, price, total_qty, arrival_time, side, order_type, time_in_force, last, expire_date`: the whole request as it was sent; `price` is empty for a market order, and `expire_date` is `no_market_date` unless the order is `GTD` |
| `OrderModified` | `modify_order` accepts a request, before any change | `seq, id, price, open_qty, arrival_time, side, order_type, last`: the new price (empty for a modify to a market order), the quantity open after the modify (the new total minus what traded), and the new order type |
| `OrderEnded` | an accepted order finishes without resting: it was fully filled (by a submit or a crossing modify), or it was an IOC, a FOK, a market order or a modify to a market order whose rest was cancelled, or a self-match stopped it | `seq, id, unfilled_qty, reason, last`: `unfilled_qty` is 0 when filled, otherwise what was cancelled; it is also 0 when a self-match decrement used the order up, so `reason` tells the two apart |

* Only `submit_order` and `modify_order` match, and only they send lifecycle events. The `apply_` calls copy a feed's report and never match; `apply_execute` sends a `Trade` because the feed reports one that already happened. The order of each call's events is described in `matching.md`.
* `trade_id` is a `TradeId`, a strong type separate from `OrderId` and `seq`, because `seq` numbers events, not trades. The book numbers its own trades 1, 2, 3, … in the order they happen; a feed's trade keeps the venue's number.
* A feed never says who the taker was, so `taker_id` is then `no_order_id`, and `aggressor` is the side opposite the resting order.

* `RemoveReason` (`Cancelled`, `Modified`, `Reduced`, `Replaced`, `Filled`, `Expired`, `SelfMatch`) exists so that a listener facing a client, such as an exchange gateway, can tell a cancel from a modify, instead of telling the client "your order was cancelled" after a modify.
* `ReduceReason` (`Reduced`, `Modified`, `Filled`, `SelfMatch`) does the same for an order that keeps its place, and `EndReason` (`Filled`, `NoLiquidity`, `InsufficientQty`, `ProtectionLimit`, `SelfMatch`) for an order that ends without resting: `NoLiquidity` when the rest of an IOC or a market order is cancelled because nothing more could trade within its limit, `InsufficientQty` when a FOK traded nothing because the book held too little within its limit, `ProtectionLimit` when a market order stopped at the book's protection limit with orders left beyond it, `SelfMatch` when it was stopped by its own firm's order.
* `SelfMatch` is in all three because a self-match can remove a resting order, cut one, or end the taker. For the resting order's owner it is a change nobody on their side asked for, so the reason is how they learn why (see "Self-match prevention" in `matching.md`).
* `OrderRejected` has no side or price because the rejected call's id may not be in the book at all (for example, cancelling an unknown id).
* Its `id` is always the order the call was about, even when it is not in the book; for `apply_replace` it is the old id, because that is the order the feed asked to change.
* Its `reason` is a `std::variant` of the nine result enums (`SubmitResult`, `CancelResult`, `ModifyResult`, `ApplyAddResult`, `ApplyCancelResult`, `ApplyModifyResult`, `ApplyReduceResult`, `ApplyReplaceResult` and `ApplyExecuteResult`), holding the exact value the rejected call returned, so no list of reasons is repeated.
* `BookEvent` is a `std::variant` of the nine events, for code that forwards a common event type object. It is trivially copyable and fits one 64-byte cache line, so it can be copied into a queue slot as it is. The largest events (`Trade`, `OrderReduced`, `OrderModified` and `OrderAccepted`) are 56 bytes. The optional price of `OrderAccepted` and `OrderModified` takes 16 bytes, so their one-byte fields (`side`, `order_type`, `last`, and `time_in_force` in `OrderAccepted`) come last, which keeps each at 56. `OrderAccepted`'s 4-byte `expire_date` comes after `last`, in what was padding; placed before `last`, padding would make it 64.

## Sequence numbers and the end of a call

* `seq` is a `SeqNum`, a strong type from `core`, so it doesn't mix up with other integral types or strong types (like `OrderId` or `Price`). It starts at `1` and grows by one for every event, including rejections, so a listener can check for lost events.
* `last` is true only on the final event emitted by an operation. A reader across a queue knows the book is consistent only after the message with `last = true` is received (the same idea as Databento's `F_LAST`).
* Events sent with `last = false` today: `OrderRemoved` with reason `Modified` inside `apply_modify`, `OrderRemoved` with reason `Replaced` inside `apply_replace`, the `Trade` of a printable `apply_execute`, every event of a `submit_order` before its final `OrderAdded` or `OrderEnded`, every event of a `modify_order` before its last one, and every `OrderRemoved` of an `expire_orders` before its last one.

## Rules

* An event that reports a change to the book (`OrderAdded`, `OrderRemoved`, `OrderReduced`) is sent after that change is made, so a listener that reads the book sees it. `OrderAccepted`, `OrderModified` and `Trade` are sent before the changes they lead to: a listener that reads the book at a `Trade` still sees the resting order as it was before the fill.
* A rejected call sends exactly one `OrderRejected` and the book is left unchanged.
* A listener must not call a function that changes the book from inside a callback, because the book may be in the middle of its own operation (for example, half-way through matching against a queue). Debug builds catch it with an `assert` on `in_callback_`; queries are allowed.
* Listener functions are `noexcept`: a listener that threw halfway through a call would leave the events sent so far disagreeing with the book (a removal reported with no matching addition).

## The listener

* `OrderBookListener` has nine virtual functions (one per event) with empty default bodies, so a listener overrides only the events it needs.
* The book takes its listener in the constructor and keeps a pointer that is never null: `OrderBook()` uses a shared, stateless `NullListener`, so the book never checks for a missing listener.
* Each book has exactly one listener, for its whole life. Fan-out to several consumers is the listener's job (or happens after a queue, on another thread), not the book's.
* The library has one ready-made listener besides `NullListener`: `EventHasher`, which rolls every event into one number (see `snapshot.md`).
* Calls go through a virtual function, which costs one indirect call per event. `final` on a concrete listener only helps code that holds that concrete type; the book holds an `OrderBookListener*`, so its calls stay virtual.

## How the book sends events

* Public operations change storage only through private helpers (`insert_resting`, `remove_resting`, `reduce_resting`, `partial_fill_resting`), which never send events. Each public operation sends its own events, so every event carries the right reason and only the final one has `last = true`.
* Matching is the one exception: `trade_resting`, `remove_self_match` and `reduce_self_match` each change one resting order and send its event, because time priority and pro-rata make the same changes and each is written once (see "The matching loop" in `matching.md`). They always send `last = false`; the operation that called them sends its final event itself.
* `send` hands one event to the listener with `in_callback_` set around the call. `reject` builds an `OrderRejected`, sends it and returns the same reason, so every refusal is one line (`return reject(...)`) that cannot forget the sequence number or `last`.

## Alternatives considered

* One struct with a kind field: simpler to store, but every event would carry fields that mean nothing for it, and nothing stops code from reading them.
* A template parameter for the listener: no virtual call, but the book would move into headers and change type with every listener. It can be revisited if measurement shows the virtual call matters.
* A list of `std::function` callbacks: more flexible, but slower, and fan-out belongs in a listener.
* Delivering a call's events together at the end: needs a buffer per call, while `last` gives the same boundary for free. This works because the book never changes something and then undoes it.

## References

- Ghosh, S. (2023). *Building Low Latency Applications with C++*. Packt. https://github.com/PacktPublishing/Building-Low-Latency-Applications-with-CPP
- Databento. *Constructing a limit order book*. https://databento.com/docs/examples/order-book/limit-order-book
- intrepidkarthi. *orderbook*. https://github.com/intrepidkarthi/orderbook
- Kotlarska, I. (2024). *Optimising Compiler Performance: A Case for Devirtualisation*. The HRT Beat. https://www.hudsonrivertrading.com/hrtbeat/optimising-compiler-performance-a-case-for-devirtualisation/
- Nasdaq. *TotalView-ITCH 5.0 Specification*. https://www.nasdaqtrader.com/content/technicalsupport/specifications/dataproducts/NQTVITCHSpecification.pdf
