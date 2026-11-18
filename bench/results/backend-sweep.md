# poll vs epoll with idle keep-alive connections

Measured 18 November 2026 on x86-64 Linux: KVM guest, 2 vCPUs of an Intel Xeon
@ 2.10 GHz, GCC 13.3, CMake Release (`-O3`). The quiet loopback server was pinned
to CPU 0 and `http_bench` to CPU 1 with `taskset`. This is a shared virtual
machine, not bare metal; compare the backends rather than the absolute numbers.
Environment: [`x86-environment.txt`](x86-environment.txt).

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j
python3 bench/backend_sweep.py build --runs 3 --output bench/results/backend-sweep.csv
```

## Method

`http_bench --idle N` first opens N keep-alive connections, completes one
`GET /health` on each (so the server has accepted and is tracking them), then
leaves them silent while 4 active clients send 40,000 `/health` requests at the
given pipeline depth. Each configuration has three runs per backend with
alternating backend order and a fresh server per run. Each run has a
throughput-only pass and a separate `--latency` pass (closed-loop, batch-start
response latency; see [connection-sweep.md](connection-sweep.md)). Every pass
asserts all responses succeeded. The table gives medians; raw rows are in
[`backend-sweep.csv`](backend-sweep.csv).

## Results

| Idle connections | Pipeline depth | poll req/s | epoll req/s | poll p99 (µs) | epoll p99 (µs) |
|---:|---:|---:|---:|---:|---:|
| 0 | 1 | 65,245 | 64,966 | 144.8 | 113.6 |
| 0 | 32 | 479,319 | 459,667 | 398.6 | 371.2 |
| 500 | 1 | 18,446 | 62,830 | 322.6 | 134.5 |
| 500 | 32 | 304,386 | 482,615 | 688.2 | 339.4 |
| 2,000 | 1 | 3,422 | **60,965** | 1,766.7 | **137.2** |
| 2,000 | 32 | 86,804 | **422,781** | 1,921.6 | **387.5** |

With no idle connections the backends are within run-to-run noise. Each `poll`
wakeup rebuilds and scans the whole descriptor array, so its cost grows with
every open connection, active or not: at 2,000 idle connections and depth 1,
throughput falls 19× from its idle-free level. The edge-triggered `epoll` loop
registers each connection once and is woken only for ready descriptors, so it
loses about 6% across the same range.

## Not measured here

Multi-loop scaling (`--threads N`, one `SO_REUSEPORT` listener and epoll set per
loop) is covered by the socket regressions and ThreadSanitizer, but this 2-vCPU
VM cannot run several server loops and the client without them competing for
the same cores, so no scaling figures are reported.
