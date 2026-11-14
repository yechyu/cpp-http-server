#!/usr/bin/env python3
"""Repeat the /health loopback benchmark and check response counts."""

import argparse
from pathlib import Path
import re
import socket
import statistics
import subprocess
import time


def wait_until_listening(server, port):
    deadline = time.monotonic() + 5
    while time.monotonic() < deadline:
        if server.poll() is not None:
            raise RuntimeError(f"HTTP server exited with status {server.returncode}")
        try:
            with socket.create_connection(("127.0.0.1", port), timeout=0.2):
                return
        except (ConnectionRefusedError, TimeoutError):
            time.sleep(0.05)
    raise TimeoutError("HTTP server did not start within five seconds")


def run_benchmark(client, port, requests, workers, depth):
    result = subprocess.run(
        [str(client), "127.0.0.1", str(port), "/health", str(requests), str(workers), str(depth)],
        check=True,
        capture_output=True,
        text=True,
        timeout=60,
    )
    print(result.stdout, end="", flush=True)
    if not re.search(rf"^Success: {requests}$", result.stdout, re.MULTILINE):
        raise RuntimeError("not all requests completed successfully")
    if not re.search(r"^Failed: 0$", result.stdout, re.MULTILINE):
        raise RuntimeError("the client reported failed requests")
    throughput = re.search(r"^Throughput: (\S+) req/sec$", result.stdout, re.MULTILINE)
    if not throughput:
        raise RuntimeError("no throughput measurement in client output")
    return float(throughput.group(1))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build_dir", type=Path)
    parser.add_argument("--requests", type=int, default=100000)
    parser.add_argument("--workers", type=int, default=4)
    parser.add_argument("--pipeline-depth", type=int, default=32)
    parser.add_argument("--runs", type=int, default=5)
    args = parser.parse_args()
    if min(args.requests, args.workers, args.pipeline_depth, args.runs) < 1:
        parser.error("counts must be positive")

    build_dir = args.build_dir.resolve()
    public_dir = Path(__file__).resolve().parents[1] / "public"
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        port = probe.getsockname()[1]

    command = [str(build_dir / "http_server"), str(port), str(public_dir), "--quiet", "--loopback"]
    with subprocess.Popen(command) as server:
        try:
            wait_until_listening(server, port)
            measurements = []
            for run in range(args.runs):
                print(f"Run {run + 1}/{args.runs}", flush=True)
                measurements.append(
                    run_benchmark(
                        build_dir / "http_bench", port, args.requests, args.workers, args.pipeline_depth
                    )
                )
        finally:
            if server.poll() is None:
                server.terminate()
            try:
                server.wait(timeout=5)
            except subprocess.TimeoutExpired:
                server.kill()
                server.wait()

    print(f"Median throughput: {statistics.median(measurements):,.0f} req/sec")
    print(f"Range: {min(measurements):,.0f}–{max(measurements):,.0f} req/sec")


if __name__ == "__main__":
    main()
