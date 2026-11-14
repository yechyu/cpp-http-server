#!/usr/bin/env python3
"""Sweep active client connections and pipeline depth on localhost."""

import argparse
import csv
from pathlib import Path
import platform
import socket
import statistics
import subprocess

from repeat_loopback import wait_until_listening


def measurement(client, port, requests, workers, depth, latency=False):
    command = [str(client), "127.0.0.1", str(port), "/health",
               str(requests), str(workers), str(depth)]
    if latency:
        command.append("--latency")
    result = subprocess.run(command, check=True, capture_output=True, text=True, timeout=90)
    values = {}
    for line in result.stdout.splitlines():
        name, separator, value = line.partition(": ")
        if separator:
            values[name] = value
    if int(values.get("Success", -1)) != requests or int(values.get("Failed", -1)) != 0:
        raise RuntimeError(f"incomplete responses: {result.stdout}")
    if int(values.get("Requests", -1)) != requests:
        raise RuntimeError("benchmark request count mismatch")

    if latency:
        if int(values.get("Latency samples", -1)) != requests:
            raise RuntimeError("latency measurement did not cover every response")
        return float(values["P99 batch-start response latency"].split()[0])
    return float(values["Throughput"].split()[0])


def positive_integer(value):
    parsed = int(value)
    if parsed < 1:
        raise argparse.ArgumentTypeError("counts must be positive")
    return parsed


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build_dir", type=Path)
    parser.add_argument("--requests", type=positive_integer, default=100000)
    parser.add_argument("--runs", type=positive_integer, default=3)
    parser.add_argument("--workers", nargs="+", type=positive_integer, default=[1, 4, 16, 64])
    parser.add_argument("--depths", nargs="+", type=positive_integer, default=[1, 8, 32])
    parser.add_argument("--output", type=Path, default=Path("http-sweep.csv"))
    args = parser.parse_args()
    if max(args.workers) > args.requests:
        parser.error("workers must not exceed the request count")

    build = args.build_dir.resolve()
    public = Path(__file__).resolve().parents[1] / "public"
    fields = ["workers", "pipeline_depth", "run", "requests", "success", "failed",
              "throughput_per_second", "p99_batch_response_us"]
    with args.output.open("w", newline="") as output:
        writer = csv.DictWriter(output, fieldnames=fields)
        writer.writeheader()
        print(f"{platform.platform()}, {platform.machine()}", flush=True)
        for workers in args.workers:
            for depth in args.depths:
                with socket.socket() as probe:
                    probe.bind(("127.0.0.1", 0))
                    port = probe.getsockname()[1]
                with subprocess.Popen(
                    [str(build / "http_server"), str(port), str(public), "--quiet", "--loopback"]
                ) as server:
                    try:
                        wait_until_listening(server, port)
                        measurement(build / "http_bench", port, max(workers, min(args.requests, 10000)), workers, depth)
                        rates = []
                        tails = []
                        for run in range(1, args.runs + 1):
                            rate = measurement(build / "http_bench", port, args.requests, workers, depth)
                            # A separate pass keeps timestamping overhead out of
                            # the throughput-only result.
                            p99 = measurement(build / "http_bench", port, args.requests, workers, depth, True)
                            rates.append(rate)
                            tails.append(p99)
                            writer.writerow(dict(zip(fields, [
                                workers, depth, run, args.requests, args.requests, 0, rate, p99
                            ])))
                            output.flush()
                        print(
                            f"connections={workers:2} depth={depth:2} "
                            f"median={statistics.median(rates):,.0f} req/s "
                            f"median p99={statistics.median(tails):,.1f} us "
                            f"failures=0", flush=True
                        )
                    finally:
                        if server.poll() is None:
                            server.terminate()
                        try:
                            server.wait(timeout=5)
                        except subprocess.TimeoutExpired:
                            server.kill()
                            server.wait()


if __name__ == "__main__":
    main()
