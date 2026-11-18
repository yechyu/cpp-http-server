# HTTP sweep after socket and framing fixes

Measured 18 November 2026 on Apple M2, 8 GB, macOS 14.5, Apple Clang 15.0.0.
Release C++20 builds use -O3 -DNDEBUG. Server logging is disabled; both the
client and server share this Mac and communicate over loopback /health.
This is the current implementation, including the half-close/framing fixes.

Each of 12 configurations has three repetitions. Every repetition uses a
100,000-response throughput pass and a separate 100,000-response latency pass,
for 7.2 million measured responses overall. Warmups are excluded. A response
latency is measured from its pipeline batch's initial send, so later responses
include queueing behind earlier responses; it is not independent per-request
service time. Values below are medians of per-run throughput and p99 values.
All runs completed with zero failed benchmark responses. No Linux performance
measurement or production traffic is claimed.

| Clients | Depth | Requests/s | Batch-start p99 (us) | Failed |
|---:|---:|---:|---:|---:|
| 1 | 1 | 36,992 | 47.0 | 0 |
| 1 | 8 | 152,072 | 66.4 | 0 |
| 1 | 32 | 240,135 | 152.2 | 0 |
| 4 | 1 | 74,288 | 83.7 | 0 |
| 4 | 8 | 209,801 | 241.1 | 0 |
| 4 | 32 | 268,787 | 792.2 | 0 |
| 16 | 1 | 97,544 | 242.3 | 0 |
| 16 | 8 | 235,620 | 764.6 | 0 |
| 16 | 32 | 277,843 | 2,733.2 | 0 |
| 64 | 1 | 96,211 | 771.8 | 0 |
| 64 | 8 | 236,722 | 2,515.5 | 0 |
| 64 | 32 | 277,298 | 10,378.5 | 0 |

## Reproduce without CMake

```sh
mkdir -p build
c++ -std=c++20 -O3 -DNDEBUG -Iinclude src/*.cpp -o build/http_server
c++ -std=c++20 -O3 -pthread bench/http_bench.cpp -o build/http_bench
python3 tests/socket_regressions.py build/http_server
python3 bench/sweep_loopback.py build --runs 3 --output build/http-sweep.csv
```

Nine socket regression tests passed in release and ASan/UBSan builds. The suite
covers fragmented POSTs, pipeline ordering, half-close response draining,
Connection: close boundaries, invalid/ambiguous framing, header/body limits,
large responses to delayed readers, reset clients and connection churn.
The tests fail on the preceding implementation for multiple corrected cases.

Raw data: `http-sweep-robustness.csv`. Prior measurements in
`connection-sweep.md` / `http-sweep.csv` describe the preceding server revision.
The local Linux/macOS GitHub Actions configuration has not run remotely yet.
