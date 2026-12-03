parse: validate_packet + decode, 10M messages, median of 7 runs; clock read ~20 ns

| packets                | msgs/pkt | M msg/s | ns/msg | GB/s | p50 ns/pkt | p99 | p99.99 |
|------------------------|------|--------|-------|------|------|------|-------|
| 1 message              |   1.0 |     83 | 12.07 |   3.7 |   41 |   42 |   167 |
| random 1-32 messages   |  16.5 |    111 |  9.01 |   3.3 |  167 |  335 |   503 |
| full (MTU) packets     |  50.4 |    114 |  8.77 |   3.3 |  463 |  543 |  1631 |
