# Mercury wire protocol (version 1)

A sequenced, packetised binary feed in the style of MoldUDP64: the exchange publishes packets
over UDP, and every message carries an implicit sequence number. A client that sees a gap asks
a TCP recovery server for the missing range.

All integers are **little-endian** and fields are **packed** (no padding). Prices are signed
integers in ticks; quantities are unsigned shares.

## Packet

```
 0               8          12      14   15   16
 +---------------+-----------+-------+----+----+------------------------+
 | seq      (u64)| session   | count |ver |flag| messages ...           |
 |               |   (u32)   | (u16) |(u8)|(u8)|                        |
 +---------------+-----------+-------+----+----+------------------------+
```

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

```
 +--------------+------+---------------------+
 | length (u16) | type | body ...            |
 +--------------+------+---------------------+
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

```
 +--------------+------------+---------------+
 | session (u32)| count (u32)| seq (u64)     |
 +--------------+------------+---------------+
```

The server answers with ordinary packets, each framed by a `u16` length prefix:

```
 +------------+--------------------------+------------+------------------ ...
 | len (u16)  | packet (len bytes)       | len (u16)  | packet
 +------------+--------------------------+------------+------------------ ...
```

The replies to one request cover `[seq, seq+count)` in order. Any part the server no longer
holds comes back as an `UNAVAILABLE` control packet, and the client then reports that range as
lost instead of waiting for it.
