#!/usr/bin/env python3
"""poll vs epoll with idle keep-alive connections held open (Linux).

Usage: python3 bench/backend_sweep.py build --runs 3 --output bench/results/backend-sweep.csv

For every (idle connections, pipeline depth) pair, each backend gets a fresh
quiet loopback server pinned to --server-cpu, and the client is pinned to
--client-cpu. Each run has a throughput-only pass and a separate --latency
pass. Backend order alternates between runs.
"""
import argparse, csv, statistics, subprocess, time
from pathlib import Path
from repeat_loopback import wait_until_listening

p = argparse.ArgumentParser(description=__doc__)
p.add_argument('build', type=Path)
p.add_argument('--runs', type=int, default=3)
p.add_argument('--requests', type=int, default=40000)
p.add_argument('--clients', type=int, default=4)
p.add_argument('--idle', type=int, nargs='+', default=[0, 500, 2000])
p.add_argument('--depths', type=int, nargs='+', default=[1, 32])
p.add_argument('--server-cpu', default='0')
p.add_argument('--client-cpu', default='1')
p.add_argument('--port', type=int, default=18181)
p.add_argument('--output', type=Path, default=Path('backend-sweep.csv'))
args = p.parse_args()
build = args.build.resolve()
public = Path(__file__).resolve().parents[1] / 'public'

def bench(idle, depth, latency):
    cmd = ['taskset', '-c', args.client_cpu, str(build / 'http_bench'), '127.0.0.1', str(args.port), '/health',
           str(args.requests), str(args.clients), str(depth), '--idle', str(idle)]
    if latency: cmd.append('--latency')
    out = subprocess.run(cmd, capture_output=True, text=True, check=True, timeout=600).stdout
    values = dict(line.split(': ', 1) for line in out.splitlines() if ': ' in line)
    if int(values['Success']) != args.requests or int(values['Failed']) != 0 or int(values['Idle connections']) != idle:
        raise RuntimeError(out)
    if latency: return float(values['P99 batch-start response latency'].split()[0])
    return float(values['Throughput'].split()[0])

rows = []
for idle in args.idle:
    for depth in args.depths:
        for run in range(1, args.runs + 1):
            for backend in (['poll', 'epoll'] if run % 2 else ['epoll', 'poll']):
                server = subprocess.Popen(['taskset', '-c', args.server_cpu, str(build / 'http_server'), str(args.port),
                                           str(public), '--quiet', '--loopback', '--backend', backend],
                                          stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
                try:
                    wait_until_listening(server, args.port)
                    throughput = bench(idle, depth, False)
                    p99 = bench(idle, depth, True)
                finally:
                    server.terminate(); server.wait(timeout=10)
                rows.append({'backend': backend, 'idle_connections': idle, 'clients': args.clients, 'pipeline_depth': depth,
                             'run': run, 'requests': args.requests, 'throughput_per_second': throughput,
                             'p99_batch_response_us': p99})
                print(f'{backend} idle={idle} depth={depth} run={run}: {throughput:.0f} req/s, p99 {p99:.1f} us', flush=True)
                time.sleep(0.2)

with args.output.open('w', newline='') as f:
    w = csv.DictWriter(f, fieldnames=list(rows[0])); w.writeheader(); w.writerows(rows)

print('idle,depth,poll_req_s,epoll_req_s,poll_p99_us,epoll_p99_us')
for idle in args.idle:
    for depth in args.depths:
        med = lambda b, k: statistics.median(r[k] for r in rows if r['backend'] == b and r['idle_connections'] == idle and r['pipeline_depth'] == depth)
        print(f"{idle},{depth},{med('poll','throughput_per_second'):.0f},{med('epoll','throughput_per_second'):.0f},"
              f"{med('poll','p99_batch_response_us'):.1f},{med('epoll','p99_batch_response_us'):.1f}")
