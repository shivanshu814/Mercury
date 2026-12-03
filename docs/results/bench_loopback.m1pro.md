loopback: 2M messages (121406 packets, 16.5 msg/pkt), one feed thread busy-polling

| case                               | sent k pkt/s | feed M msg/s | live pkts seen | recovered | requests | lost | srtt us | stream |
|------------------------------------|------|------|-------|---------|------|-----|------|-------|
| 100k pkt/s clean                   |   100 |  1.06 |  48.1% |  1259581 |  23472 |    0 | 1525.0 | exact |
| 100k pkt/s 1% loss                 |   100 |  0.99 |  49.6% |  1232104 |  23329 |    0 | 1661.2 | exact |
| 100k pkt/s burst loss              |   100 |  1.08 |  51.0% |  1213743 |  23010 |    0 | 1705.6 | exact |
| 100k pkt/s in 256-pkt bursts, 1% loss |   100 |  1.17 |  56.2% |  1001083 |  11742 |    0 | 1468.7 | exact |
| 200k pkt/s 1% loss + dup + reorder |   200 |  1.49 |  37.7% |  1441288 |  19699 |    0 | 1519.4 | exact |
| unpaced (kernel drops)             |   293 |  1.83 |  31.3% |  1533763 |  15563 |    0 | 1605.2 | exact |
