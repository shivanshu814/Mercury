# Benchmarks

Two machines:

- **Linux**: GitHub Actions `ubuntu-24.04`, 4 vCPU Intel Xeon 6975P-C, GCC 14, `-O3`, no `-march`.
  CI reruns this on every push (job `benchmarks`); the tables land in the run's summary.
- **M1 Pro**: macOS, Apple Clang 21, `-O3 -mcpu=native`.

Raw output: [`results/`](results). Reproduce with
`cmake --preset release && cmake --build --preset release && ./build/release/bench/<name>`.

Every recovery row is a correctness check as well as a measurement: "exact" means the handler's
stream digest equals the exchange journal's, and (for `bench_pipeline`) that its book checksum
equals a book built from the clean journal.

## Parse: `validate_packet` + `decode`

10M generated messages (46% adds, 20% deletes, 14% executions, 10% cancels, 6% replaces,
4% trades). Median of 7 runs. Latency is per packet, measured with a ~20 ns clock read.

| packets | msgs/pkt | Linux M msg/s | Linux ns/msg | M1 M msg/s | M1 ns/msg | M1 p50 / p99 ns per packet |
|---|---|---|---|---|---|---|
| 1 message | 1.0 | 84 | 11.9 | 83 | 12.1 | 41 / 42 |
| random 1–32 messages | 16.5 | 104 | 9.6 | 111 | 9.0 | 167 / 335 |
| full (MTU) packets | 50.4 | 98 | 10.2 | 114 | 8.8 | 463 / 543 |

Where the ~9 ns goes on the M1: validating the header and walking every length prefix costs
**~1.2 ns/msg**. Almost all the rest is the type dispatch, because a random mix of six message
types defeats the indirect-branch predictor. A real feed has the same mix, so this table does not
use a friendlier one.

## Hot path: in-order packets

5M messages in packets of 1–32, median of 5 runs, no loss.

| stage | Linux M msg/s | Linux ns/msg | M1 M msg/s | M1 ns/msg | M1 p50 / p99 / p99.99 ns per packet |
|---|---|---|---|---|---|
| sequencer only | 226 | 4.4 | 381 | 2.6 | 42 / 125 / 295 |
| sequencer + decode + book | 33 | 30.2 | 40 | 24.7 | 423 / 927 / 9727 |

The sequencer's fast path delivers straight from the receive buffer, so its cost is framing plus
one call per message. The book dominates: ~13 ns in the order map and ~12 ns in the price
ladder. Before the ladder replaced sorted vectors the book cost 47 ns/msg (see
[MERCURY_DESIGN.md](MERCURY_DESIGN.md#the-book)).

## Recovery under impairment (simulated clock)

5M messages through sequencer + decode + book, with an in-process recovery server 30 µs away.
Packets arrive every 2 µs, except in traffic bursts (every 20 ns). Default config: 65,536-slot
ring, 100 µs gap timeout, adaptive retransmit timeout. Linux run shown; the M1 numbers are
identical except throughput.

| profile | packets lost | reordered + duplicated | holes | messages recovered | requests | retries | lost | M msg/s | result |
|---|---|---|---|---|---|---|---|---|---|
| clean | 0% | 0 | 0 | 0 | 0 | 0 | 0 | 23.2 | exact |
| 1% loss | 1.00% | 0 | 3,017 | 51,085 | 3,017 | 0 | 0 | 22.4 | exact |
| 10% loss | 9.92% | 0 | 26,985 | 497,467 | 26,985 | 0 | 0 | 19.6 | exact |
| burst loss (Gilbert-Elliott) | 2.08% | 0 | 294 | 105,934 | 294 | 0 | 0 | 23.1 | exact |
| 20% duplicates | 0% | 60,653 | 0 | 0 | 0 | 0 | 0 | 22.4 | exact |
| 20% reordered (up to 32 packets) | 0% | 60,653 | 47,310 | 0 | 0 | 0 | 0 | 20.6 | exact |
| traffic bursts + 1% loss | 1.00% | 0 | 3,017 | 51,085 | 3,017 | 0 | 0 | 23.2 | exact |
| lossy recovery link (30% of requests dropped) | 2.01% | 0 | 5,971 | 105,046 | 8,557 | 2,586 | 0 | 22.6 | exact |
| everything at once | 3.11% | 44,173 | 17,338 | 2,184,733 | 12,864 | 416 | 0 | 19.4 | exact |

How to read it:

- **Requests track holes one for one.** Each hole is requested once it is old enough, and
  adjacent unrequested holes merge, so a 2% burst loss costs 294 requests rather than one per
  lost packet.
- **Reordering costs no requests.** 47k holes opened and closed inside the 100 µs gap timeout.
- **A dropped request is retried within a few RTTs.** Before the adaptive timeout, the
  lossy-link row reported 3.4M messages lost (see the design doc).
- **"Everything" re-fetches a lot.** It combines bursts of 4,096 packets arriving 20 ns apart
  (~68k messages in 82 µs) with request loss. A burst that outruns the 65,536-slot ring
  overflows, and the overflow is fetched again over TCP. The result is still exact; the fix is a
  ring sized for burst × RTT.

## Real sockets: exchange and feed over loopback

2M messages, the exchange's publisher and recovery-server threads plus one busy-polling feed
thread, over real UDP and TCP. "Live pkts seen" is the share of datagrams the kernel delivered;
the feed recovers the rest over TCP.

**Linux (recvmmsg, 64 datagrams per call)**

| case | sent k pkt/s | feed M msg/s | live pkts seen | recovered | requests | lost | SRTT µs | result |
|---|---|---|---|---|---|---|---|---|
| 100k pkt/s clean | 100 | 1.65 | 100% | 0 | 0 | 0 | – | exact |
| 100k pkt/s, 1% loss | 100 | 1.65 | 100% | 20,675 | 1,217 | 0 | 13.9 | exact |
| 100k pkt/s, burst loss | 100 | 1.65 | 100% | 37,962 | 122 | 0 | 30.3 | exact |
| 100k pkt/s in 256-packet bursts, 1% loss | 100 | 1.65 | 100% | 20,675 | 1,217 | 0 | 18.9 | exact |
| 200k pkt/s, 1% loss + dup + reorder | 200 | 3.29 | 100% | 20,449 | 1,224 | 0 | 11.9 | exact |
| **unpaced** | **613** | **10.10** | **100%** | 0 | 0 | 0 | – | exact |

Paced rows run at the publisher's rate (100k pkt/s × 16.5 msg/pkt = 1.65M msg/s). Unpaced, the
publisher tops out at 613k pkt/s and the feed keeps up with every datagram: **10.1M messages/s
end to end over real sockets**, about a third of the in-memory pipeline's rate, with the rest
going to syscalls.

**M1 Pro (recv loop)**

| case | sent k pkt/s | feed M msg/s | live pkts seen | recovered | requests | lost | SRTT µs | result |
|---|---|---|---|---|---|---|---|---|
| 100k pkt/s clean | 100 | 1.06 | 48% | 1,259,581 | 23,472 | 0 | 1525 | exact |
| 200k pkt/s, 1% loss + dup + reorder | 200 | 1.49 | 38% | 1,441,288 | 19,699 | 0 | 1519 | exact |
| unpaced | 293 | 1.83 | 31% | 1,533,763 | 15,563 | 0 | 1605 | exact |

On this Mac a `recv()` of one 300-byte loopback datagram costs **25–33 µs** (an empty `recv()`
costs 0.45 µs). That points to something on the per-packet path, such as a network extension,
and caps any single UDP socket at ~35k datagrams/s. Changing the receiver's thread QoS, using
blocking receives, or `poll()` made no difference, and the kernel counts the losses as "dropped
due to full socket buffers". So on this machine the table measures recovery under 50–70% kernel
loss rather than ingest speed. Every run still finishes exact: about 1.5M messages a run come
back over TCP, at a measured RTT of ~1.5 ms through a busy server.

## Method notes

- Throughput figures are medians; latency histograms are log-linear (32 buckets per power of
  two, ≤ 3% high).
- The pipeline's recovery runs use a simulated clock, so they are deterministic and their
  throughput includes the simulator's own work (impairment, packet building for replies).
- The parse and hot-path tables time whole runs and divide, so the clock read is not part of the
  per-message figure. The per-packet percentiles do include one ~20 ns clock read.
