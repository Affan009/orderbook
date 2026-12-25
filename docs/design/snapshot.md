# Snapshot and hashes

## What they are for

* Two books that should be the same can be compared: a replay with the original run, or a copy built from a feed with the exchange's own book.
* `snapshot()` copies every resting order, so two books can be compared order by order, without knowing how either book stores them.
* A hash turns a whole book, or a whole run, into one 64-bit number. Two numbers are easy to print, store and compare. When they differ, something differs, and the snapshots show where.
* There are three hashes, because there are three questions:

| Hash | Question it answers | What goes in |
|---|---|---|
| `state_hash(snapshot)` | do both books hold the same orders? | every field of every row |
| `public_state_hash(snapshot)` | do both books look the same to the public? | what a public feed shows: id, side, price, open quantity and queue order |
| `EventHasher` | did both runs get there in the same way? | every field of every event, in the order sent |

* Example: one book adds a buy of 100 @ 18742. Another adds a buy of 150 with the same id, price and time, then reduces it by 50. Both now hold the same order, so their snapshots and both state hashes are equal. Their event hashes differ, because the second book sent one event more.

## The snapshot

* A `BookSnapshot` has two lists of `OrderRow`, `bids` and `asks`. In each list the best price comes first, and orders at the same price are oldest first. So the place of a row is its priority, and two books that hold the same orders in a different queue are not equal.
* An `OrderRow` holds the same fields as an `Order` except the side, which is the list the row is in. If a row also stored its side, the two could disagree.
* It is a type of its own and not `Order`, so the book can change how it stores orders without changing the snapshot.
* It carries every field, including the owner, the time in force and what has already executed. Without them, two books could look equal and still act differently on the next request.
* The arrival time is included, because it is given to the book from outside and never read from a clock. A replay gives the same times, so they don't make equal runs differ.
* It is a copy: later changes to the book don't touch it.
* It holds only orders. The book's settings (`BookConfig`) and its event and trade counters are not in it, so two books with different match rules can have equal snapshots.
* It allocates memory and walks the whole book, so it is not for the matching path.

## The state hashes

* Each list goes in as its side, then its number of rows, then the rows. The side is needed because a row doesn't name it: without it, a bid would hash like the same order as an ask. The number of rows marks where the list ends.
* The rows are read from the lists, never from `orders_by_id_`, because the order of an `std::unordered_map` is not fixed.
* `public_state_hash` leaves out what a public feed doesn't show: the owner, the time in force, the expire date and the self-match group. It also leaves out two fields that a correct copy may hold differently: the executed quantity, because someone who joined late missed the earlier trades, and the arrival time, because the feed's time need not be the one the exchange's book stored.
* Example: the exchange's book holds a buy of 100 that has traded 40. A trader who joins now sees a buy of 60, with no owner and nothing executed. The two `state_hash` values differ, and the two `public_state_hash` values are equal.
* Both hash functions name every field of a row, also the ones they don't use. A field added to `OrderRow` then stops the build in both, until someone decides whether it goes in.
* A state hash reads every row, so it is for checkpoints and not for every event.

## The event hash

* `EventHasher` is a listener (see `events.md`). It adds each event to one running number, so it keeps no events and its cost per event doesn't grow with the book.
* Each event goes in as its name (`EventName`), then its fields. The name is needed because two kinds of event can carry the same numbers. A new event is added at the end of `EventName`, because a changed order would change every hash.
* An optional price goes in as a flag (is there a price?), then the price if there is one. Otherwise no price and a price of 0 could hash the same, and 0 can be a real price.
* The reason of an `OrderRejected` goes in as which result enum it is, then its value, because the same number means different things in different enums.
* `seq` and `last` are included, so a lost event, or a call that ends in a different place, changes the hash.
* It only hashes and doesn't pass events on. A book has one listener, so a book that uses it has no other.

## The hash function

* A hash function turns input of any length into one number of a fixed size. The same input always gives the same number, and a different input almost always gives a different one.
* All three hashes use `core::Fnv1a`, the 64-bit version of FNV-1a, a simple and public hash function. It keeps one number, which starts at a fixed value. For each byte of the input it XORs the byte into the number, then multiplies the number by a fixed prime, which spreads the change over the other bits.
* Every byte works on the result of the bytes before it, so the order counts: 1 then 2 gives a different hash than 2 then 1.
* It was chosen because it is a few lines of code with no dependency, and it takes its input piece by piece, which `EventHasher` needs.
* Every number goes in as 8 bytes, lowest byte first, whatever the machine's own byte order is. So the same book gives the same hash on every machine.
* **Why not `std::hash`?** Its result may differ between standard libraries, and even between two runs of a program. These hashes are compared between runs and machines.
* Equal inputs always give equal hashes. Different inputs can give the same hash too, but by accident this is very unlikely with 64 bits. To be certain, compare the snapshots.
* It gives no protection against someone who makes two inputs match on purpose, as a cryptographic hash would. It is only used to catch mistakes.

## Alternatives considered

* Comparing the books directly, without a snapshot: it would tie the comparison to how one book stores its orders.
* One state hash for everything: a trader's copy could never match the exchange's, because the feed doesn't show the owner.
* A state hash kept up to date on every change: it would add work to every operation for a number that is only read at checkpoints.
* A cryptographic hash: slower, and it protects against something that is not a danger here.

## References

- Noll, L., Vo, K., Eastlake, D., & Hansen, T. *The FNV Non-Cryptographic Hash Algorithm* (RFC 9923). https://www.rfc-editor.org/rfc/rfc9923.html
- cppreference. *std::hash*. https://en.cppreference.com/w/cpp/utility/hash
- Nasdaq. *TotalView-ITCH 5.0 Specification*. https://www.nasdaqtrader.com/content/technicalsupport/specifications/dataproducts/NQTVITCHSpecification.pdf
