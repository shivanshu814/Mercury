loopback: 2M messages (121406 packets, 16.5 msg/pkt), one feed thread busy-polling

| case                               | sent k pkt/s | feed M msg/s | live pkts seen | recovered | requests | lost | srtt us | stream |
|------------------------------------|------|------|-------|---------|------|-----|------|-------|
| 100k pkt/s clean                   |   100 |  1.65 | 100.0% |        0 |      0 |    0 |    0.0 | exact |
| 100k pkt/s 1% loss                 |   100 |  1.65 | 100.0% |    20675 |   1217 |    0 |   13.9 | exact |
| 100k pkt/s burst loss              |   100 |  1.65 | 100.0% |    37962 |    122 |    0 |   30.3 | exact |
| 100k pkt/s in 256-pkt bursts, 1% loss |   100 |  1.65 | 100.0% |    20675 |   1217 |    0 |   18.9 | exact |
| 200k pkt/s 1% loss + dup + reorder |   200 |  3.29 | 100.0% |    20449 |   1224 |    0 |   11.9 | exact |
| unpaced (kernel drops)             |   613 | 10.10 | 100.0% |        0 |      0 |    0 |    0.0 | exact |
