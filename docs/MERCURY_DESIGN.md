# Mercury design

Mercury is the receive side of an exchange market-data feed: it takes a sequenced binary feed
over UDP, turns a lossy, duplicated, reordered packet stream into every message exactly once and
in order, recovers what the network lost from a TCP retransmission server, and keeps an
order-by-order book for every instrument. The wire format is in [PROTOCOL.md](PROTOCOL.md);
measurements are in [BENCHMARKS.md](BENCHMARKS.md).

## Shape

```mermaid
flowchart LR
    subgraph EX[exchange: mercury_exchange]
        OF[OrderFlow] --> JN[Journal] --> PK[Packetizer] --> IM[Impairer<br/>loss · bursts · dup · reorder]
        JN --> RS[RecoveryServer<br/>gated by the published watermark]
    end
    subgraph FD[feed handler: mercury_feed]
        RX[UdpReceiver<br/>recvmmsg] --> SQ[Sequencer<br/>ring · holes · RTO]
        RC[RecoveryClient<br/>non-blocking] --> SQ
        SQ -- requests --> RC
        SQ --> FS[FeedSink: decode] --> BK[MarketBook]
    end
    IM -- UDP --> RX
    RC <-- TCP --> RS
```

The handler is one busy-polling thread: drain a UDP batch, drain recovery replies, run the
sequencer's timers. Nothing on that thread blocks, allocates in steady state, or makes a virtual
call. The sequencer, codec and book are header-only templates, so the sink and the recovery
channel inline into the loop.

## Decoding

Messages are packed on the wire, but the structs handlers receive are not. `Fields<M>` lists a
struct's members in wire order, and `encode()`/`decode_body()` copy each one at a compile-time
offset:

```cpp
template <> struct Fields<OrderCancel> {
    static constexpr auto value = std::make_tuple(&OrderCancel::ts, &OrderCancel::order_id, &OrderCancel::qty);
};
```

That compiles to the same unaligned loads as reading a `#pragma pack` struct. The first version
did use packed structs, and UBSan flagged every `std::max`, container insert and `EXPECT_EQ` that
bound a reference to one of their misaligned fields. Packing is a wire concern, so it now stays
in the codec.

`validate_packet()` walks every length prefix before anything is applied, so a corrupt datagram
is rejected whole instead of half-delivered. Messages longer than the struct a receiver knows
are accepted and the tail ignored, so a later protocol version can append fields.

## The sequencer

### State

```mermaid
flowchart LR
    D["delivered<br/>(below next_)"] --> H1["hole"] --> B1["buffered"] --> H2["hole"] --> B2["buffered"] --> U["not seen yet<br/>(from high_)"]
    subgraph W["[next_, high_): ring slot = seq & mask"]
        H1
        B1
        H2
        B2
    end
```

**Invariant:** every sequence number in `[next_, high_)` is either buffered in the ring, inside
exactly one hole, or inside a range the server declared unavailable.

- **Fast path.** A packet whose first sequence number is `next_`, with no gap open, is delivered
  straight from the receive buffer: no copy, no hole bookkeeping, ~2.6 ns per message.
- **Ring.** A message that arrives early is copied into a 64-byte slot (`seq`, `len`, 48 bytes of
  message) at `seq & mask`. A slot is empty if its `seq` is not the one being asked for, so
  duplicates cost one compare, and draining is a loop over consecutive slots.
- **Holes.** A hole opens only when `high_` jumps past unseen sequence numbers, so the deque of
  holes stays sorted by sequence number *and* by age. Messages that arrive but do not fit in the
  ring are treated as unseen and get a hole of their own.

### Recovering a hole

```mermaid
stateDiagram-v2
    direction LR
    [*] --> Opened
    Opened --> Requested: gap_timeout, or ring half full
    Requested --> Filled: reply
    Requested --> Requested: timeout, retry with doubled RTO
    Requested --> Lost: oldest hole and over max_retries, or UNAVAILABLE
    Filled --> [*]: popped when next_ passes
    Lost --> [*]: reported via on_loss()
```

- A hole is requested once it outlives `gap_timeout` (100 µs), so reordering inside that window
  costs no request at all. A half-full ring skips the wait.
- Requests never reach past the end of the ring, because a reply that cannot be stored is
  wasted. A hole cut off by that limit is split there, so every hole is either fully requested
  or not at all, and has its own attempt count. Only never-requested holes merge with a new
  neighbour, which keeps a burst of overflow to a few large requests instead of one per packet.
- **Retransmit timeout**, in the style of RFC 6298: SRTT + 4·RTTVAR, sampled only from first
  attempts (Karn's rule) and clamped to [1 ms, 1 s]. Each retry doubles a hole's timeout. A
  server that is busy rather than dead shows up as a longer RTT and is waited for, instead of
  being sent duplicate work. The exception is the oldest hole while the ring is half full: it
  blocks all delivery, so it retries without backoff.
- A hole gives up only once it is the oldest, after `max_retries` (10), and only for the part
  that was actually requested. Delivery continues after it, and the sink's `on_loss()` says
  exactly which range is missing. An `UNAVAILABLE` reply from the server ends the wait at once.

### Bugs found on the way

| Found by | Symptom | Cause |
|---|---|---|
| UBSan | misaligned reference binding | packed structs reached handlers (fixed in the codec, above) |
| loopback run | 54 messages "lost" while the server answered | retries spent while replies were queued; later replaced by the RTO |
| loopback run | loss at startup | feed started before the exchange; client reconnected every 100 ms, retries ran out in 50 ms |
| `bench_pipeline` | 3.4M of 5M messages lost with 30% request loss | merged holes inherited attempt counts; give-up skipped never-requested ranges; the "busy" hold never retried dropped requests |
| `bench_loopback` | RTT always 0 | one clock read per loop iteration; replies arrived within the same iteration as the request |

Each fix landed with a test that fails on the old behaviour.

## Recovery transport

- **Client.** A non-blocking socket. Requests queue in an outbound buffer flushed on each poll;
  replies are reassembled from a 1 MB input buffer into length-framed packets that re-enter the
  sequencer as `Source::Recovery`. A malformed frame drops the connection. If the channel is
  down, `request()` reconnects first, at most every 10 ms.
- **Server.** Its own thread. It serves only what the publisher has marked `published`, so a
  request can never see the future, and it reports anything older than its retention window
  as `UNAVAILABLE`.

## The book

- **Orders.** An open-addressing map keyed by order id: linear probing, Fibonacci hashing (ids
  are mostly sequential), backward-shift deletion so there are no tombstones, load ≤ 0.5.
- **Levels.** A price ladder per side: a dense array indexed by `price - base`, with the touch kept
  as an index. Add, cancel and execute touch one 16-byte cell; only emptying the best level walks
  to the next occupied one. Out-of-range prices grow and re-centre the ladder, and a price more
  than 2^20 ticks from the rest of the side is rejected instead of allocating without bound.

  | Levels as … | ns/msg (decode + book) |
  |---|---|
  | sorted vector, linear-then-binary search | 47 |
  | sorted vector, branchless lower_bound | 36 |
  | price ladder | 25 |

  The order map alone is ~13 ns of that.
- **Untrusted input.** A message naming an order the book does not know (possible only after a
  reported loss) is counted and ignored. That counter is the signal that the book needs a
  snapshot.

## Verification

- **Oracle.** The simulator generates order flow that is always valid against the book it builds,
  and `Digest` is an order-sensitive hash of `(seq, bytes)`. A run passes only if the handler's
  digest equals the journal's, and its book checksum equals a book built from the clean journal.
- **Property tests.** Ten impairment profiles × four seeds, on a simulated clock, so they are
  deterministic and independent of host speed.
- **End to end.** The exchange's threads and the feed over real loopback sockets.
- **Reference book.** The book is checked against a `std::map` implementation over 200k messages.
- **CI.** GCC 14 and Clang 18 on Linux, Clang on macOS, ASan + UBSan, TSan, and a Linux
  benchmark job.

## Limits

- One feed per session, one thread. Fanning out to consumers (for example over an SPSC ring
  from [Atom](https://github.com/shivanshu814/Atom)) is out of scope.
- No snapshot channel: after a reported loss the book stays as it is, and the unknown-order
  counter says so.
- The ring must cover a burst's worth of messages per recovery round trip. A burst longer than
  the ring overflows and is fetched again over TCP: still correct, but expensive (see the
  "everything" row in the benchmarks).
