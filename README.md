# Mercury

A market-data feed handler in C++20. It receives a simulated exchange feed over UDP, parses a
binary protocol, and keeps sequence integrity under packet loss, duplicates, reordering and
bursts, recovering missing messages over TCP.

## Build

```sh
cmake --preset debug && cmake --build --preset debug && ctest --preset debug
```
