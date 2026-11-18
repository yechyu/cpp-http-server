> Historical measurement of the server before the socket/framing fixes.
> See [current results](robustness-sweep.md).

# HTTP client-count and pipeline-depth sweep

Measured 18 November 2026 on a MacBook Air, Apple M2 (arm64), 8 GB,
macOS 14.5, Apple Clang 15.0.0. Results are specific to this host and workload.

## Reproduce

From the repository root:

```sh
mkdir -p build
c++ -std=c++20 -O3 -Iinclude src/*.cpp -o build/http_server
c++ -std=c++20 -O3 -pthread bench/http_bench.cpp -o build/http_bench
python3 bench/sweep_loopback.py build --requests 100000 --runs 3 --output build/http-sweep.csv
```

## Method

The quiet server binds to IPv4 loopback and serves `/health`. The client uses
1, 4, 16 or 64 workers, one connection per worker, with pipeline depths 1, 8 or
32. Worker threads start together. The sweep starts a fresh server for each
configuration and warms it with 10,000 requests.

Each of the three repetitions has two separate passes of 100,000 responses:
a throughput-only pass, then an instrumented latency pass. Across all 12
configurations, this checks 7.2 million measured responses plus warmups.
Every pass asserts the requested number of successful responses and zero
failures. Throughput wall time includes client-thread and connection setup.

Latency is measured from immediately before sending a pipelined batch until
each complete response is read by the client. Requests within a batch share
the start timestamp. These values include client scheduling, send/receive,
buffer parsing and pipeline queueing. They are closed-loop, batch-start
response latencies. They are distinct from server processing latency.
The instrumented pass's p99 includes timestamping overhead and is computed
across all successful responses. The table reports the median of the three
per-pass p99 values, alongside median throughput from the uninstrumented
passes. The client and server share this laptop's CPU.

The optional `--latency` argument also works directly with `http_bench`.
Worker connection failures now produce counted failures and a nonzero exit.

## Results

| Clients | Pipeline depth | Median throughput (req/s) | Median batch-start p99 (us) | Failures |
|---:|---:|---:|---:|---:|
| 1 | 1 | 37,915 | 36.7 | 0 |
| 1 | 8 | 153,266 | 66.1 | 0 |
| 1 | 32 | 241,331 | 151.8 | 0 |
| 4 | 1 | 74,449 | 82.5 | 0 |
| 4 | 8 | 215,204 | 229.5 | 0 |
| 4 | 32 | 277,484 | 757.8 | 0 |
| 16 | 1 | 97,930 | 229.6 | 0 |
| 16 | 8 | 240,312 | 735.9 | 0 |
| 16 | 32 | 286,570 | 2,548.8 | 0 |
| 64 | 1 | 96,913 | 880.1 | 0 |
| 64 | 8 | 243,265 | 2,571.7 | 0 |
| 64 | 32 | 289,639 | 9,480.5 | 0 |

At four clients and depth 32, median throughput was 277,484 requests/s and
median batch-start response p99 was 757.8 us. At 64 clients and depth 32,
throughput was 289,639 requests/s and p99 was 9,480.5 us. More concurrent
pipelined work increased response tail time while throughput approached a
plateau on this laptop.

The earlier 348,262 requests/s user run and 259,463 requests/s development run
remain separate observations. This sweep uses synchronised client starts and
different repeated-run conditions. Raw data are in `http-sweep.csv`.
