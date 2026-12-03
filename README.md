# Mercury

[![CI](https://github.com/shivanshu814/Mercury/actions/workflows/ci.yml/badge.svg)](https://github.com/shivanshu814/Mercury/actions/workflows/ci.yml)
![C++20](https://img.shields.io/badge/C%2B%2B-20-blue)
![platforms](https://img.shields.io/badge/platforms-Linux%20%7C%20macOS-lightgrey)

A low-latency market-data feed handler in C++20. It receives a sequenced binary exchange feed
over UDP, delivers every message **exactly once and in order** despite packet loss, duplicates,
reordering and bursts, recovers gaps from a TCP retransmission server, and maintains an
order-by-order book for every instrument. It comes with an exchange simulator that can impair
its own feed on purpose.

```mermaid
flowchart LR
    subgraph EX[mercury_exchange]
        OF[order flow] --> PK[packetizer] --> IM[impairer<br/>loss · dup · reorder]
        PK --> RS[recovery server]
    end
    subgraph FD[mercury_feed]
        RX[UDP receiver<br/>recvmmsg] --> SQ[Sequencer<br/>ring · holes · adaptive RTO] --> DC[decode] --> BK[MarketBook]
        SQ -- gap requests --> RC[recovery client]
        RC -- replies --> SQ
    end
    IM -- UDP --> RX
    RC <-- TCP --> RS
```

## Results

| | Linux (Xeon, CI) | M1 Pro |
|---|---|---|
| Parse (validate + decode), mixed packets | **104M msg/s**, 9.6 ns/msg | **111M msg/s**, 9.0 ns/msg |
| Sequencer fast path | 226M msg/s, 4.4 ns/msg | 381M msg/s, 2.6 ns/msg |
| Sequencer + decode + order book | 33M msg/s, 30 ns/msg | 40M msg/s, 25 ns/msg |
| End to end over real UDP/TCP sockets, unpaced | **10.1M msg/s**, 100% of datagrams received | limited by macOS loopback ([why](docs/BENCHMARKS.md#real-sockets-exchange-and-feed-over-loopback)) |
| Recovery: 9 impairment profiles × 5M messages | **all exact**: stream digest and book checksum match the exchange's | same |

The recovery profiles range from clean through 10% loss, Gilbert-Elliott burst loss, 20%
duplicates, 20% reordering, traffic bursts and a recovery link that drops 30% of requests, to all
of these at once. "Exact" is checked, not assumed: the handler's order-sensitive digest of
`(seq, bytes)` must equal the exchange journal's, and its book must hash the same as one built
from the clean journal. Full tables are in [docs/BENCHMARKS.md](docs/BENCHMARKS.md).

## How it works

- **Wire format.** MoldUDP64-style framing: a 16-byte packet header carries the first sequence
  number, and length-prefixed messages of at most 48 bytes follow (adds, executions, cancels,
  deletes, replaces, trades). Little-endian and packed on the wire; handlers get naturally
  aligned structs, decoded field by field at compile-time offsets.
  [docs/PROTOCOL.md](docs/PROTOCOL.md)
- **Sequencer.** In-order packets are delivered straight from the receive buffer. Early
  messages go into a ring of 64-byte slots indexed by `seq & mask`. Each gap becomes a *hole*,
  requested once it outlives a 100 µs reorder window, with a TCP-style adaptive retransmit
  timeout (SRTT + 4·RTTVAR, Karn's rule, exponential backoff) and a precise `on_loss()` range if
  recovery really fails.
- **Recovery.** A non-blocking TCP client that never stalls the feed thread, and a server that
  serves only what has been published and marks anything older than its retention `UNAVAILABLE`.
- **Book.** An open-addressing order map (backward-shift deletion, no tombstones) plus a price
  ladder per side, so adds, cancels and executions touch one 16-byte cell. That cut book
  maintenance from 47 to 25 ns/msg against sorted vectors.
- **One thread.** Busy-poll the UDP batch, then recovery replies, then timers. No locks,
  allocation or virtual calls on the hot path.

The design doc covers the invariants, the hole lifecycle, and five bugs that sanitizers,
benchmarks and loopback runs found, each fixed with a test that fails on the old behaviour:
[docs/MERCURY_DESIGN.md](docs/MERCURY_DESIGN.md).

## Build and test

Requires CMake ≥ 3.25, Ninja and a C++20 compiler (GCC 14, Clang 18 and Apple Clang are tested).

```sh
cmake --preset debug   && cmake --build --preset debug   && ctest --preset debug
cmake --preset asan    && cmake --build --preset asan    && ctest --preset asan     # ASan + UBSan
cmake --preset tsan    && cmake --build --preset tsan    && ctest --preset tsan
cmake --preset release && cmake --build --preset release                           # + benchmarks
```

98 tests: the codec, the parser's rejection of every malformed-packet shape, the sequencer's
edge cases, property tests (10 impairment profiles × 4 seeds against the journal digest), the
book against a `std::map` reference, recovery-link behaviour (retention, reconnects, foreign
sessions), and end-to-end runs over real loopback sockets.

## Run it

Start the feed first, then the exchange:

```sh
./build/release/apps/mercury_feed --port 30001 --recovery-port 30002
./build/release/apps/mercury_exchange --port 30001 --recovery-port 30002 \
    --messages 2000000 --rate 200000 --loss 0.01 --burst-loss 0.0005 --dup 0.01 --reorder 0.01
```

```
session complete: 2000000 messages in 0.611 s (3.27 M msg/s)
gaps 1224, requests 1224, retries 0, recovered 20449, lost 0, max depth 1876
book: 20001 live orders, checksum 0dd1fa8caedaf116; unknown-order messages 0
digest 4c588c4dca89eef7          ← equals the digest mercury_exchange prints
```

Both binaries take `--help`. The exchange supports multicast (`--host 239.1.1.1`, feed
`--group 239.1.1.1`), pacing in bursts (`--burst 256`), and a retention limit
(`--retain 100000`) to exercise `UNAVAILABLE` replies. The feed exits non-zero unless the session
completed with nothing lost.

## Benchmarks

```sh
./build/release/bench/bench_parse      # parse throughput and per-packet latency
./build/release/bench/bench_pipeline   # hot path, plus recovery correctness under 9 impairment profiles
./build/release/bench/bench_loopback   # exchange and feed over real sockets
```

## Layout

```
include/mercury/   protocol, parser, sequencer, order book (header-only core)
include/mercury/net/, src/net/   UDP receiver and sender, TCP recovery client
include/mercury/sim/, src/sim/   order-flow generator, packetizer, impairer, publisher, recovery server, replay harness
apps/              mercury_exchange, mercury_feed
tests/  bench/  docs/
```

Related: [Atom](https://github.com/shivanshu814/Atom) (lock-free queues and memory reclamation)
and [Aether](https://github.com/shivanshu814/Aether) (matching engine).
