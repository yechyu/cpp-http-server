# HTTP/1.1 Server from Scratch in C++20

A systems-level HTTP server implemented from scratch in C++20.

## Features

- Manual HTTP/1.1 request parsing
- `GET` and `POST` support
- Static file serving from `public/`
- Basic routing
- Non-blocking sockets
- Two event-loop backends: edge-triggered `epoll` (Linux default) and portable `poll` (macOS default)
- Optional multi-loop mode (`--threads N`): one `SO_REUSEPORT` listener and epoll set per loop, no shared connection state
- Multiple concurrent clients
- Keep-alive support for HTTP/1.1
- Optional structured request logging
- High-throughput benchmark client with persistent connections, concurrency, and HTTP pipelining

## Event-loop backends

```bash
./build/http_server 8080 public --quiet --loopback --backend epoll   # Linux default
./build/http_server 8080 public --quiet --loopback --backend poll    # portable, macOS default
./build/http_server 8080 public --quiet --loopback --threads 4       # four independent loops
```

The `epoll` backend registers each connection once for
`EPOLLIN | EPOLLOUT | EPOLLRDHUP | EPOLLET`, so the steady state makes no
`epoll_ctl` calls and a wakeup costs O(ready connections) instead of `poll`'s
O(open connections). Edge triggering requires draining reads and writes to
`EAGAIN` and attempting a write as soon as a response is queued; both backends
share the same buffering, parsing and response code. Connections are stored in
an fd-indexed table with a generation counter, so an event for a descriptor
closed earlier in the same batch (and possibly reused) is ignored.

With 2,000 idle keep-alive connections open and 4 active clients on x86-64
Linux, `epoll` served **60,965 req/s vs 3,422 for `poll`** (17.8×) at pipeline
depth 1, with p99 batch latency of 137 µs vs 1,767 µs. With no idle
connections the two are equal. [Method and full results](bench/results/backend-sweep.md).

The socket regressions run against `poll`, `epoll`, and both with four loops
(`ctest`, or `SERVER_ARGS="--backend epoll --threads 4" python3 tests/socket_regressions.py build/http_server`),
and pass under ASan/UBSan and ThreadSanitizer.

## Build without CMake

```bash
g++ -std=c++20 src/*.cpp -Iinclude -O3 -march=native -pthread -o http_server
g++ -std=c++20 bench/http_bench.cpp -O3 -march=native -pthread -o http_bench
```

## Build with CMake

```bash
mkdir -p build
cd build
cmake ..
make
```

## Run the server

For benchmarking, use `--quiet` to disable request logging and `--loopback` to bind IPv4 localhost.

```bash
./http_server 8080 public --quiet --loopback
```

For development logging:

```bash
./http_server 8080 public
```

## Test manually

Open another terminal:

```bash
curl http://localhost:8080/
curl http://localhost:8080/health
curl http://localhost:8080/static/index.html
curl -X POST http://localhost:8080/echo -d "hello from curl"
```

## Benchmark

Arguments:

```bash
./http_bench <host> <port> <path> <requests> <concurrency> <pipeline_depth> [--latency] [--idle N]
```

`--idle N` holds N completed keep-alive connections open and silent during the run.

Example:

```bash
./http_bench 127.0.0.1 8080 /health 100000 4 32
```

The upgraded benchmark client keeps connections open, sends pipelined HTTP requests, and uses multiple worker threads. This removes most TCP connection setup overhead and better measures the server request path.

Example result from a local run in this environment:

```text
Requests: 100000
Success: 100000
Failed: 0
Concurrency: 4
Pipeline depth: 32
Elapsed: 0.713104 s
Throughput: 140232 req/sec
```

### Reproduce the résumé measurement

The résumé run used a MacBook Air with an Apple M2 (arm64), 8 GB of memory,
macOS 14.5, and Apple Clang 15.0.0. From the repository root, build both
executables with the release flags used for the measurement:

```bash
mkdir -p build
clang++ -std=c++20 -O3 -pthread -Iinclude src/*.cpp -o build/http_server
clang++ -std=c++20 -O3 -pthread bench/http_bench.cpp -o build/http_bench
```

Run the quiet server in one terminal:

```bash
./build/http_server 8080 public --quiet --loopback
```

Run the same workload in another:

```bash
./build/http_bench 127.0.0.1 8080 /health 100000 4 32
```

That local run completed all 100,000 requests with zero failures in 0.385412 s,
or **259,463 requests/s**. The earlier example reports a separate run. Both
measure quiet-server throughput for a small pipelined keep-alive response over
loopback, rather than internet, file-serving, or POST throughput.

To repeat the benchmark with a private loopback server and print a median and
range, stop the manually launched server and run:

```bash
python3 bench/repeat_loopback.py build --runs 5
```

The runner checks all request counts on every run and stops its server on exit.

## Connection and pipeline sweep

`bench/sweep_loopback.py` measures 1-64 clients and pipeline depths 1-32,
with separate throughput and batch-start response-latency passes.
[Commands, methodology and results](bench/results/connection-sweep.md)
include three runs per configuration and the raw results.

## Socket and framing regression checks

The Python-standard-library suite exercises the real server over loopback:
fragmented POST requests, ordered pipelining, TCP write-half-close, the
Connection: close boundary, invalid/ambiguous Content-Length framing, header
and body size limits, a 4 MiB echo to a delayed reader, client resets, and
concurrent connection churn. It launches and stops its own loopback-only server.

```bash
c++ -std=c++20 -O3 -DNDEBUG -pthread -Iinclude src/*.cpp -o build/http_server
python3 tests/socket_regressions.py build/http_server
```

With CMake and Python 3 installed, use `ctest --test-dir build --output-on-failure`.
For a sanitizer run, compile with `-O1 -g -fsanitize=address,undefined
-fno-omit-frame-pointer` instead of `-O3 -DNDEBUG`.

The server supports Content-Length framing, rejecting duplicate lengths and
unsupported Transfer-Encoding instead of accepting ambiguous request boundaries.
Headers are limited to 64 KiB and bodies to 8 MiB. TCP half-close now drains
complete requests and pending responses; Connection: close stops further
requests on that connection. Reset peers cannot terminate the process via
SIGPIPE. This is an educational HTTP subset; TLS, chunked transfer coding and
production resource management are outside the implementation.

[Current post-fix sweep and test results](bench/results/robustness-sweep.md)
include 7.2 million measured loopback responses and raw CSV data. The local
GitHub Actions workflow configures release and sanitizer regressions on Linux
and macOS; hosted execution is pending a push.
