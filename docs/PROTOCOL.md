# Mercury wire protocol (version 1)

A sequenced, packetised binary feed in the style of MoldUDP64: the exchange publishes packets
over UDP, and every message carries an implicit sequence number. A client that sees a gap asks
a TCP recovery server for the missing range.

All integers are **little-endian** and fields are **packed** (no padding). Prices are signed
integers in ticks; quantities are unsigned shares.

## Packet

```mermaid
---
config:
  packet:
    bitsPerRow: 128
---
packet-beta
0-63: "seq (u64)"
64-95: "session (u32)"
96-111: "count (u16)"
112-119: "version"
120-127: "flags"
```

Bit offsets; the header is 16 bytes and the messages follow it.

| Field   | Meaning                                                                    |
|---------|----------------------------------------------------------------------------|
| seq     | Sequence number of the first message in the packet                         |
| session | Feed session; a client ignores packets from any other session              |
| count   | Number of messages, or a control value (below)                             |
| version | `1`                                                                        |
| flags   | Bit 0 `UNAVAILABLE`: the recovery server cannot supply `[seq, seq+count)`  |

The n-th message of a packet (counting from 0) has sequence number `seq + n`. A packet fits in
one 1500-byte Ethernet frame: at most 1472 bytes of UDP payload.

### Control packets

| count    | flags         | Meaning                                                     |
|----------|---------------|-------------------------------------------------------------|
| `0`      | 0             | Heartbeat. `seq` is the next sequence number to be sent     |
| `0xFFFF` | 0             | End of session. `seq` is one past the last message          |
| `n`      | `UNAVAILABLE` | Recovery reply: messages `[seq, seq+n)` are gone for good   |

Heartbeats matter for integrity: if the last packets before a quiet period are lost, the
heartbeat is the only way the client learns that it is behind.

## Message

Every message starts with a 3-byte header:

```mermaid
---
config:
  packet:
    bitsPerRow: 64
---
packet-beta
0-15: "length (u16)"
16-23: "type"
24-63: "body ..."
```

`length` counts the whole message, header included. A receiver accepts a message **longer**
than the structure it knows and ignores the extra bytes, so a later version can append fields
without breaking older clients. Messages are at most 48 bytes.

| Type | Name           | Size | Body                                                                 |
|------|----------------|------|----------------------------------------------------------------------|
| `A`  | AddOrder       | 36   | ts u64, order_id u64, instrument u32, price i64, qty u32, side u8    |
| `E`  | OrderExecuted  | 31   | ts u64, order_id u64, qty u32, match_id u64                          |
| `X`  | OrderCancel    | 23   | ts u64, order_id u64, qty u32 (shares removed)                       |
| `D`  | OrderDelete    | 19   | ts u64, order_id u64                                                 |
| `U`  | OrderReplace   | 39   | ts u64, old_order_id u64, new_order_id u64, price i64, qty u32       |
| `P`  | Trade          | 36   | ts u64, instrument u32, price i64, qty u32, side u8, match_id u64    |

`side` is `'B'` or `'S'`. `ts` is nanoseconds since the start of the session. A replace keeps
the instrument and side of the old order and loses its queue position.

## Recovery (TCP)

The client sends fixed 16-byte requests:

```mermaid
---
config:
  packet:
    bitsPerRow: 128
---
packet-beta
0-31: "session (u32)"
32-63: "count (u32)"
64-127: "seq (u64)"
```

The server answers with ordinary packets, each framed by a `u16` length prefix:

```mermaid
flowchart LR
    L1["len (u16)"] --> P1["packet (len bytes)"] --> L2["len (u16)"] --> P2["packet"] --> M["..."]
```

The replies to one request cover `[seq, seq+count)` in order. Any part the server no longer
holds comes back as an `UNAVAILABLE` control packet, and the client then reports that range as
lost instead of waiting for it.
