parse: validate_packet + decode, 10M messages, median of 7 runs; clock read ~22 ns

| packets                | msgs/pkt | M msg/s | ns/msg | GB/s | p50 ns/pkt | p99 | p99.99 |
|------------------------|------|--------|-------|------|------|------|-------|
| 1 message              |   1.0 |     84 | 11.93 |   3.7 |   36 |   42 |   351 |
| random 1-32 messages   |  16.5 |    104 |  9.61 |   3.1 |  171 |  455 | 10751 |
| full (MTU) packets     |  50.4 |     98 | 10.20 |   2.8 |  471 |  975 | 13055 |
