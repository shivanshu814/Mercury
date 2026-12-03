hot path: in-order packets (1-32 msgs), 5M messages, median of 5 runs

| stage                        | M msg/s | ns/msg | p50 ns/pkt | p99 | p99.99 |
|------------------------------|--------|-------|------|------|-------|
| sequencer                    |  225.5 |  4.43 |    75 |   455 |  10239 |
| sequencer + decode + book    |   33.1 | 30.19 |   487 |  1375 |  22015 |

recovery: 5M messages through sequencer + book, simulated clock, 30 us recovery RTT

| profile              | pkts lost | reord+dup | holes | recovered | requests | retries | lost | M msg/s | stream & book |
|----------------------|------|------|------|---------|------|-----|-----|------|-------|
| clean                |  0.00% |      0 |      0 |        0 |      0 |     0 |    0 |  23.2 | exact |
| 1% loss              |  1.00% |      0 |   3017 |    51085 |   3017 |     0 |    0 |  22.4 | exact |
| 10% loss             |  9.92% |      0 |  26985 |   497467 |  26985 |     0 |    0 |  19.6 | exact |
| burst loss           |  2.08% |      0 |    294 |   105934 |    294 |     0 |    0 |  23.1 | exact |
| 20% duplicates       |  0.00% |  60653 |      0 |        0 |      0 |     0 |    0 |  22.4 | exact |
| 20% reordered        |  0.00% |  60653 |  47310 |        0 |      0 |     0 |    0 |  20.6 | exact |
| traffic bursts + loss |  1.00% |      0 |   3017 |    51085 |   3017 |     0 |    0 |  23.2 | exact |
| lossy recovery link  |  2.01% |      0 |   5971 |   105046 |   8557 |  2586 |    0 |  22.6 | exact |
| everything           |  3.11% |  44173 |  17338 |  2184733 |  12864 |   416 |    0 |  19.4 | exact |
