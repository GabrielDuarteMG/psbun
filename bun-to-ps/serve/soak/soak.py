"""psbun-serve soak and leak runner.

  python3 soak/soak.py --target ref|psbun --duration SECONDS [--concurrency 16] [--sample-interval 60]

Runs the contract fixture supervised, drives a weighted keep-alive load, samples /healthz and
checks numeric criteria (RSS growth and slope, fds, unexpected statuses, refused connections,
restarts, /hello p99). Writes build/serve-soak/<target>-<UTC>.json; exits 1 if any criterion fails.
SPDX-License-Identifier: GPL-3.0-or-later
"""
from __future__ import annotations

import argparse
import datetime
import http.client
import json
import os
import random
import statistics
import sys
import threading
import time
from pathlib import Path

SERVE = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(SERVE / 'contract'))
MIB = 1048576
OUT = SERVE.parent / 'build/serve-soak'

# (weight, kind, method, path, body, expected status)
MIX = [
    (50, 'hello', 'GET', '/hello', None, 200),
    (20, 'echo', 'POST', '/echo', b'e' * 4096, 200),
    (15, 'stream', 'GET', '/stream?kb=256', None, 200),
    (10, 'cancel', None, '/stream-forever', None, None),
    (5, 'throw', 'GET', '/throw', None, 500),
]
WEIGHTS = [m[0] for m in MIX]


class Stats:
    def __init__(self):
        self.lock = threading.Lock()
        self.requests = 0
        self.unexpected = 0
        self.statuses: dict[str, int] = {}
        self.conn_errors = 0
        self.refused = 0
        self.hello_ms = [0] * 10001  # 1 ms buckets, last bucket = 10 s or more

    def add(self, kind, status, expected, elapsed_ms=None):
        with self.lock:
            self.requests += 1
            key = f'{kind}:{status}'
            self.statuses[key] = self.statuses.get(key, 0) + 1
            if expected is not None and status != expected:
                self.unexpected += 1
            if elapsed_ms is not None:
                self.hello_ms[min(int(elapsed_ms), 10000)] += 1

    def error(self, refused):
        with self.lock:
            self.conn_errors += 1
            self.refused += int(refused)

    def percentile(self, p):
        total = sum(self.hello_ms)
        if not total:
            return None
        rank, seen = total * p, 0
        for ms, count in enumerate(self.hello_ms):
            seen += count
            if seen >= rank:
                return ms
        return 10000


def load_worker(instance, stats: Stats, stop: threading.Event, seed):
    import harness  # noqa: WPS433
    rng = random.Random(seed)
    client = harness.Client(instance, timeout=30)
    conn = None
    while not stop.is_set():
        _, kind, method, path, body, expected = rng.choices(MIX, WEIGHTS)[0]
        try:
            if kind == 'cancel':
                sock = harness.raw_connect(instance)
                try:
                    sock.sendall(b'GET /stream-forever HTTP/1.1\r\nHost: soak\r\n\r\n')
                    _, _, data = harness.read_head(sock)
                    while len(data) < 4096:
                        chunk = sock.recv(4096)
                        if not chunk:
                            break
                        data += chunk
                finally:
                    sock.close()
                stats.add(kind, 200, None)
                continue
            conn = conn or client.connection()
            start = time.perf_counter()
            res = client.request(method, path, body=body, conn=conn)
            elapsed = (time.perf_counter() - start) * 1000
            stats.add(kind, res.status, expected, elapsed if kind == 'hello' else None)
            if res.header('connection') == 'close':
                conn.close()
                conn = None
        except ConnectionRefusedError:
            stats.error(True)
            conn = None
            time.sleep(0.2)
        except (OSError, http.client.HTTPException):
            stats.error(False)
            if conn:
                conn.close()
            conn = None
    if conn:
        conn.close()


def slope_mib_per_hour(samples):
    if len(samples) < 2:
        return 0.0
    xs = [s['t'] / 3600 for s in samples]
    ys = [s['rssBytes'] / MIB for s in samples]
    mx, my = statistics.fmean(xs), statistics.fmean(ys)
    den = sum((x - mx) ** 2 for x in xs)
    return sum((x - mx) * (y - my) for x, y in zip(xs, ys)) / den if den else 0.0


def evaluate(samples, idle_fds, stats: Stats, duration, target, start_pid):
    warm = min(600, duration / 6)
    base = [s for s in samples if warm <= s['t'] <= 2 * warm] or [s for s in samples if s['t'] >= warm][:1]
    post = [s for s in samples if s['t'] >= warm]
    checks = {}
    if not base or not post:
        checks['enough_samples'] = {'ok': False, 'detail': f'{len(samples)} samples, warm-up {warm}s'}
        return checks, warm
    rss_base = statistics.median(s['rssBytes'] for s in base)
    rss_end = post[-1]['rssBytes']
    checks['rss_end'] = {'ok': rss_end <= rss_base * 1.10 + 16 * MIB,
                         'detail': f'end {rss_end / MIB:.1f} MiB, limit {(rss_base * 1.10 + 16 * MIB) / MIB:.1f} MiB'}
    slope = slope_mib_per_hour(post)
    checks['rss_slope'] = {'ok': slope <= 1.0, 'detail': f'{slope:.3f} MiB/h over {len(post)} samples'}
    fd_base_values = [s['fds'] for s in base if s.get('fds') is not None]
    fd_post = [s['fds'] for s in post if s.get('fds') is not None]
    if fd_base_values and fd_post:
        fd_base = statistics.median(fd_base_values)
        checks['fds_max'] = {'ok': max(fd_post) <= fd_base + 16, 'detail': f'max {max(fd_post)}, baseline {fd_base}'}
        checks['fds_idle'] = {'ok': idle_fds is not None and idle_fds <= fd_base + 4,
                              'detail': f'after 30 s idle {idle_fds}, baseline {fd_base}'}
    else:
        checks['fds'] = {'ok': False, 'detail': 'no fd samples'}
    rate = stats.unexpected / stats.requests if stats.requests else 1
    checks['unexpected_status'] = {'ok': rate <= 0.0001, 'detail': f'{stats.unexpected}/{stats.requests}'}
    checks['refused'] = {'ok': stats.refused == 0, 'detail': str(stats.refused)}
    pids = {s['pid'] for s in samples}
    restarts = max(s['restarts'] for s in samples)
    checks['no_restart'] = {'ok': pids == {start_pid} and restarts == 0, 'detail': f'pids {sorted(pids)}, restarts {restarts}'}
    p99 = stats.percentile(0.99)
    limit = 1500 if target == 'psbun' else 250
    checks['hello_p99'] = {'ok': p99 is not None and p99 <= limit, 'detail': f'{p99} ms (limit {limit})'}
    return checks, warm


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('--target', choices=['ref', 'psbun'], required=True)
    parser.add_argument('--duration', type=int, required=True)
    parser.add_argument('--concurrency', type=int, default=16)
    parser.add_argument('--sample-interval', type=float, default=60)
    options = parser.parse_args(argv)
    os.environ['CONTRACT_TARGET'] = options.target
    import harness  # noqa: WPS433 - reads CONTRACT_TARGET at import

    target = harness.make_target()
    target.setup()
    instance = None
    try:
        instance = target.start('soak', {'PSBUN_LOG_LEVEL': 'warn'}, supervise=True)
        start_pid = instance.pid
        stats, stop = Stats(), threading.Event()
        workers = [threading.Thread(target=load_worker, args=(instance, stats, stop, i), daemon=True)
                   for i in range(options.concurrency)]
        for w in workers:
            w.start()
        samples, t0 = [], time.monotonic()
        fd_every = 300 if options.target == 'psbun' else options.sample_interval
        last_fd, last_fd_t = None, -fd_every
        next_sample = 0.0
        while (elapsed := time.monotonic() - t0) < options.duration:
            if elapsed >= next_sample:
                try:
                    h = instance.health()
                    if options.target == 'psbun':
                        if elapsed - last_fd_t >= fd_every:
                            last_fd, last_fd_t = instance.fd_count(), elapsed
                        fds = last_fd
                    else:
                        fds = h['fds']
                    samples.append({'t': round(elapsed, 1), 'rssBytes': h['rssBytes'], 'fds': fds,
                                    'pid': h['pid'], 'restarts': h['restarts'], 'requests': stats.requests})
                    print(json.dumps(samples[-1]), flush=True)
                except (OSError, http.client.HTTPException, ValueError) as error:
                    print(f'sample failed: {error!r}', flush=True)
                next_sample += options.sample_interval
            time.sleep(min(1.0, max(0.0, next_sample - elapsed)))
        stop.set()
        for w in workers:
            w.join(40)
        time.sleep(30)
        idle_fds = instance.fd_count()
        checks, warm = evaluate(samples, idle_fds, stats, options.duration, options.target, start_pid)
        instance.signal('SIGTERM')
        code = instance.wait_exit(45)
        checks['clean_exit'] = {'ok': code == 0, 'detail': f'exit {code}'}
        instance = None
        report = {
            'target': options.target, 'bunVersion': target.version(), 'duration': options.duration,
            'concurrency': options.concurrency, 'warmupS': warm, 'requests': stats.requests,
            'statuses': stats.statuses, 'connErrors': stats.conn_errors,
            'helloP50Ms': stats.percentile(0.5), 'helloP99Ms': stats.percentile(0.99),
            'checks': checks, 'passed': all(c['ok'] for c in checks.values()), 'samples': samples,
        }
        OUT.mkdir(parents=True, exist_ok=True)
        stamp = datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%SZ')
        path = OUT / f'{options.target}-{stamp}.json'
        path.write_text(json.dumps(report, indent=1))
        for name, check in checks.items():
            print(f'{"ok  " if check["ok"] else "FAIL"} {name}: {check["detail"]}')
        print(f'report: {path}')
        return 0 if report['passed'] else 1
    finally:
        if instance:
            instance.stop()
        target.teardown()


if __name__ == '__main__':
    sys.exit(main())
