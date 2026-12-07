"""psbun-serve contract suite: the same assertions against reference Bun and psbun.

  cd bun-to-ps/serve && CONTRACT_TARGET=ref python3 -m unittest discover -s contract -p 'test_contract.py' -v
  cd bun-to-ps/serve && PS5_HOST=<console> CONTRACT_TARGET=psbun python3 -m unittest discover -s contract -p 'test_contract.py' -v

SPDX-License-Identifier: GPL-3.0-or-later
"""
from __future__ import annotations

import functools
import json
import os
import socket
import sys
import threading
import time
import unittest
import uuid
from concurrent.futures import ThreadPoolExecutor

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import harness  # noqa: E402
from harness import Client, decode_chunked, observe, raw_connect, read_head  # noqa: E402
from wsclient import BINARY, CLOSE, TEXT, WebSocket  # noqa: E402

TARGET = harness.make_target()
PSBUN = harness.TARGET == 'psbun'
MIB = 1048576


def setUpModule():
    TARGET.setup()


def tearDownModule():
    try:
        print(f'\nresults: {harness.write_results(TARGET.version())}', file=sys.stderr)
    finally:
        TARGET.teardown()


def _parse_ts(ts):
    from datetime import datetime
    return datetime.fromisoformat(ts.replace('Z', '+00:00')).timestamp()


def _recorded(test_id, fn):
    @functools.wraps(fn)
    def run(self):
        harness.record_result(test_id, False)
        fn(self)
        harness.record_result(test_id, True)
    return run


class ContractCase(unittest.TestCase):
    """Each subclass gets its own instance: ENV overrides on top of the base, SUPERVISE for cli.js."""
    NAME = None
    ENV: dict = {}
    SUPERVISE = False
    instance = None

    def __init_subclass__(cls, **kwargs):
        super().__init_subclass__(**kwargs)
        for attr, value in list(vars(cls).items()):
            if attr.startswith('test_') and callable(value):
                setattr(cls, attr, _recorded(f'{cls.__name__}.{attr}', value))

    @classmethod
    def setUpClass(cls):
        cls.instance = TARGET.start(cls.NAME or cls.__name__.lower(), cls.env(), supervise=cls.SUPERVISE)
        cls.client = Client(cls.instance)

    @classmethod
    def env(cls):
        return dict(cls.ENV)

    @classmethod
    def tearDownClass(cls):
        if cls.instance:
            cls.instance.stop()

    def tid(self):
        return f'{type(self).__name__}.{self._testMethodName}'

    def get(self, path, hash_body=True, **kw):
        res = self.client.get(path, **kw)
        observe(self.tid(), res, hash_body)
        return res

    def request(self, method, path, hash_body=True, **kw):
        res = self.client.request(method, path, **kw)
        observe(self.tid(), res, hash_body)
        return res

    def stats(self):
        return self.client.get('/stats').json()


class HttpBasics(ContractCase):
    NAME = 'base'

    def test_hello(self):
        res = self.get('/hello')
        self.assertEqual((res.status, res.text()), (200, 'hello'))

    def test_json(self):
        res = self.get('/json')
        self.assertEqual(res.header('content-type'), 'application/json;charset=utf-8')
        self.assertEqual(res.json(), {'a': 1})

    def test_redirect(self):
        res = self.get('/redirect')
        self.assertEqual((res.status, res.header('location')), (302, '/hello'))

    def test_empty(self):
        res = self.get('/empty')
        self.assertEqual((res.status, res.body), (204, b''))

    def test_head(self):
        res = self.request('HEAD', '/hello')
        self.assertEqual(res.status, 200)
        self.assertEqual(res.header('content-length'), '5')
        self.assertEqual(res.body, b'')

    def test_status_reason(self):
        # Bun writes its own reason phrase; a custom statusText does not reach the wire.
        res = self.get('/status?code=418&text=Teapot')
        self.assertEqual((res.status, res.reason), (418, "I'm a Teapot"))

    def test_req_query(self):
        res = self.get('/req?a=1&b=x%20y', hash_body=False)
        body = res.json()
        self.assertEqual(body['method'], 'GET')
        self.assertEqual(body['pathname'], '/req')
        self.assertEqual(body['search'], '?a=1&b=x%20y')
        self.assertTrue(body['url'].endswith(f':{self.instance.port}/req?a=1&b=x%20y'), body['url'])

    def test_echo_json(self):
        payload = json.dumps({'k': [1, 2, 'ü']}).encode()
        res = self.request('POST', '/echo', body=payload, headers={'content-type': 'application/json'})
        self.assertEqual((res.status, res.body), (200, payload))
        self.assertEqual(res.header('content-type'), 'application/json')

    def test_form_multipart(self):
        boundary = 'psbunboundary'
        body = (f'--{boundary}\r\nContent-Disposition: form-data; name="field"\r\n\r\nvalue\r\n'
                f'--{boundary}\r\nContent-Disposition: form-data; name="file"; filename="a.txt"\r\n'
                f'Content-Type: text/plain\r\n\r\nabc\r\n--{boundary}--\r\n').encode()
        res = self.request('POST', '/form', body=body,
                           headers={'content-type': f'multipart/form-data; boundary={boundary}'})
        self.assertEqual(res.json(), {'field': 'value', 'file': {'name': 'a.txt', 'size': 3,
                                                                  'type': 'text/plain;charset=utf-8'}})

    def test_routes_static(self):
        res = self.get('/r/static')
        self.assertEqual((res.status, res.text()), (200, 'static'))

    def test_routes_params(self):
        res = self.get('/r/users/42')
        self.assertEqual(res.json(), {'id': '42'})

    def test_unknown_path(self):
        self.get('/no/such/path')  # parity only

    def test_ip(self):
        body = self.get('/ip', hash_body=False).json()
        self.assertIsInstance(body['address'], str)
        self.assertIn(body['family'], ('IPv4', 'IPv6'))


class Headers(ContractCase):
    NAME = 'base'

    def test_set_cookie_twice(self):
        res = self.get('/cookies')
        self.assertEqual(res.headers_all('set-cookie'), ['a=1; Path=/', 'b=2; Path=/; HttpOnly'])

    def test_echo_headers(self):
        body = self.get('/echo-headers', hash_body=False, headers={'X-Mixed-Case': 'Some Value'}).json()
        self.assertEqual(body['x-mixed-case'], 'Some Value')
        self.assertNotIn('X-Mixed-Case', body)

    def test_headers_api(self):
        self.assertEqual(self.get('/headers-api').json(), {
            'multi': 'a, b', 'hadSingle': True, 'hasSingle': False, 'setCookie': ['a=1', 'b=2'],
            'missing': None, 'entries': [['x-multi', 'a, b'], ['set-cookie', 'a=1'], ['set-cookie', 'b=2']],
        })


class Bodies(ContractCase):
    NAME = 'base'

    def test_chunked_upload_counted(self):
        def chunks():
            for _ in range(64):
                yield b'z' * 16384  # 1 MiB total: at the instance's 1 MiB body limit
        res = self.request('POST', '/count', body=chunks(), encode_chunked=True)
        self.assertEqual(res.json(), {'bytes': MIB})

    def test_content_length_over_limit_413(self):
        # Headers only: the server answers 413 before reading (and closes before) the body.
        sock = raw_connect(self.instance)
        try:
            sock.sendall(f'POST /count HTTP/1.1\r\nHost: x\r\nContent-Length: {2 * MIB}\r\n\r\n'.encode())
            status, headers, _ = read_head(sock)
        finally:
            sock.close()
        self.assertEqual(status, 413)

    def test_chunked_over_limit(self):
        def chunks():
            for _ in range(128):
                yield b'z' * 16384
        try:
            res = self.client.request('POST', '/count', body=chunks(), encode_chunked=True)
            observe(self.tid(), res)
        except (OSError, harness.http.client.HTTPException) as error:
            harness.RESULTS.setdefault(self.tid(), {'passed': False, 'observed': []})['observed'].append(
                {'error': type(error).__name__})

    def test_stream_response(self):
        res = self.get('/stream?kb=1024')
        self.assertEqual(len(res.body), MIB)
        self.assertEqual(res.header('transfer-encoding'), 'chunked')


class Backpressure(ContractCase):
    NAME = 'backpressure'
    # The paused client stalls the server's write; idleTimeout counts a stalled write as idle
    # (on the PS5's small send buffer the 4 s base timeout closes it mid-body), so it is raised.
    ENV = {'PSBUN_IDLE_TIMEOUT_S': '30'}

    def test_pull_stream_respects_slow_reader(self):
        before = self.stats()['bigPulledBytes']
        sock = raw_connect(self.instance, rcvbuf=65536, timeout=30)
        try:
            sock.sendall(b'GET /big?mb=32 HTTP/1.1\r\nHost: x\r\n\r\n')
            status, headers, rest = read_head(sock)
            self.assertEqual(status, 200)
            time.sleep(3)
            pulled = self.stats()['bigPulledBytes'] - before
            self.assertLessEqual(pulled, 6 * MIB)
            data = bytearray(rest)
            while not data.endswith(b'\r\n0\r\n\r\n'):
                chunk = sock.recv(1 << 20)
                if not chunk:
                    break
                data += chunk
        finally:
            sock.close()
        self.assertEqual(len(decode_chunked(bytes(data))), 32 * MIB)


class Cancellation(ContractCase):
    NAME = 'base'

    def test_client_disconnect_cancels_stream_and_aborts_signal(self):
        cancelled0, aborted0 = self.stats()['cancelled'], self.instance.health()['aborted']
        sock = raw_connect(self.instance)
        sock.sendall(b'GET /stream-forever HTTP/1.1\r\nHost: x\r\n\r\n')
        _, _, data = read_head(sock)
        while len(data) < 10240:
            data += sock.recv(4096)
        sock.close()
        deadline = time.monotonic() + 2
        while time.monotonic() < deadline:
            if self.stats()['cancelled'] > cancelled0 and self.instance.health()['aborted'] > aborted0:
                return
            time.sleep(0.1)
        self.fail(f'stats {self.stats()} health {self.instance.health()}')


class Timeouts(ContractCase):
    NAME = 'base'

    def test_idle_keepalive_closed(self):
        conn = self.client.connection()
        try:
            self.assertEqual(self.client.request('GET', '/hello', conn=conn).status, 200)
            conn.sock.settimeout(15)
            start = time.monotonic()
            self.assertEqual(conn.sock.recv(1), b'')
        finally:
            conn.close()
        self.assertTrue(3 <= time.monotonic() - start <= 8, time.monotonic() - start)  # idleTimeout 4 s

    def test_silent_connection_closed(self):
        # Before the first request Bun applies its own header timeout (13 s on 1.4.5), not idleTimeout.
        sock = raw_connect(self.instance, timeout=25)
        start = time.monotonic()
        try:
            self.assertEqual(sock.recv(1), b'')
        finally:
            sock.close()
        self.assertLessEqual(time.monotonic() - start, 20)

    def test_request_timeout_504(self):
        start = time.monotonic()
        res = self.get('/slow?ms=5000', hash_body=False)
        elapsed = time.monotonic() - start
        self.assertEqual(res.status, 504)
        self.assertEqual(res.json()['error'], 'request_timeout')
        self.assertTrue(2.5 <= elapsed <= 4.5, elapsed)


class ServerTimeout(ContractCase):
    NAME = 'server-timeout'
    ENV = {'PSBUN_REQUEST_TIMEOUT_MS': '0'}  # only server.timeout(req, 1) may end the request

    def test_server_timeout_closes(self):
        sock = raw_connect(self.instance, timeout=10)
        start = time.monotonic()
        data = b''
        try:
            sock.sendall(b'GET /req-timeout HTTP/1.1\r\nHost: x\r\n\r\n')
            while chunk := sock.recv(4096):
                data += chunk
        except ConnectionResetError:
            pass
        finally:
            sock.close()
        # uSockets timers tick every 4 s, so a 1 s server.timeout closes within one to two ticks,
        # long before the handler's 10 s sleep ends.
        self.assertLess(time.monotonic() - start, 8.5)
        self.assertEqual(data, b'')


class Errors(ContractCase):
    NAME = 'base'

    def test_throw_returns_500_and_process_lives(self):
        pid = self.instance.health()['pid']
        res = self.get('/throw')
        self.assertEqual((res.status, res.text()), (500, 'Something went wrong!'))
        res = self.get('/throw-async')
        self.assertEqual((res.status, res.text()), (500, 'Something went wrong!'))
        self.assertEqual(self.get('/hello').status, 200)
        self.assertEqual(self.instance.health()['pid'], pid)


class ErrorsDev(ContractCase):
    NAME = 'dev'
    ENV = {'NODE_ENV': 'development'}

    def test_throw_dev_html(self):
        res = self.get('/throw', hash_body=False)
        self.assertEqual(res.status, 500)
        self.assertTrue(res.header('content-type').startswith('text/html'), res.header('content-type'))


class Ops(ContractCase):
    NAME = 'base'

    def test_healthz(self):
        res = self.get('/healthz', hash_body=False)
        self.assertEqual(res.status, 200)
        self.assertEqual(set(res.json()), {'status', 'pid', 'uptimeS', 'inflight', 'websockets', 'rssBytes',
                                           'loopLagMs', 'fds', 'aborted', 'timeouts', 'rejected', 'restarts',
                                           'version', 'platform'})

    def test_request_id_echo(self):
        rid = f'req-{uuid.uuid4().hex}'
        res = self.client.get('/hello', headers={'x-request-id': rid})
        self.assertEqual(res.header('x-request-id'), rid)

    def test_offload_keeps_loop_free(self):
        limit = 1.5 if PSBUN else 0.3
        with ThreadPoolExecutor(2) as pool:
            slow = pool.submit(self.client.get, '/offload?ms=1000')
            time.sleep(0.1)
            start = time.monotonic()
            hello = self.client.get('/hello')
            elapsed = time.monotonic() - start
            self.assertEqual(slow.result().json(), {'done': True})
        self.assertEqual(hello.status, 200)
        self.assertLess(elapsed, limit)


class OpsOverload(ContractCase):
    NAME = 'overload'
    ENV = {'PSBUN_MAX_INFLIGHT': '4'}

    def test_max_inflight_503(self):
        with ThreadPoolExecutor(16) as pool:
            results = list(pool.map(lambda _: Client(self.instance).get('/slow?ms=1500'), range(16)))
        overloaded = [r for r in results if r.status == 503]
        self.assertTrue(overloaded, [r.status for r in results])
        self.assertEqual(overloaded[0].json(), {'error': 'overloaded'})
        self.assertEqual(overloaded[0].header('retry-after'), '1')


class WebSocketCase(ContractCase):
    NAME = 'base'

    def ws(self, **kw):
        return WebSocket(self.instance.host, self.instance.port, **kw)

    def test_echo_text_and_binary(self):
        ws = self.ws()
        try:
            ws.send_text('héllo')
            self.assertEqual(ws.recv(), (TEXT, 'héllo'.encode()))
            ws.send_binary(b'\x00\x01\xff')
            self.assertEqual(ws.recv(), (BINARY, b'\x00\x01\xff'))
        finally:
            ws.close()
            ws.shutdown()

    def test_publish_subscribe(self):
        a, b = self.ws(), self.ws()
        try:
            time.sleep(0.1)
            a.send_text('pub:x')
            self.assertEqual(b.recv(), (TEXT, b'x'))
            a.sock.settimeout(0.5)
            with self.assertRaises(socket.timeout):
                a.recv()
        finally:
            for ws in (a, b):
                ws.close()
                ws.shutdown()

    def test_close_code_and_reason(self):
        ws = self.ws()
        ws.close(4000, 'bye')
        try:
            ws.recv()  # server close frame
        except (OSError, ConnectionError):
            pass
        ws.shutdown()
        deadline = time.monotonic() + 2
        while time.monotonic() < deadline and self.stats()['lastClose'] != {'code': 4000, 'reason': 'bye'}:
            time.sleep(0.1)
        self.assertEqual(self.stats()['lastClose'], {'code': 4000, 'reason': 'bye'})

    def test_backpressure_and_drain(self):
        before = self.stats()
        ws = self.ws(rcvbuf=65536, timeout=30)
        try:
            ws.send_text('flood:128')
            time.sleep(2)
            got = 0
            while got < 128:
                opcode, payload = ws.recv()
                self.assertEqual((opcode, len(payload)), (BINARY, 65536))
                got += 1
        finally:
            ws.close()
            ws.shutdown()
        time.sleep(0.3)
        after = self.stats()
        self.assertGreaterEqual(after['wsBackpressured'] - before['wsBackpressured'], 1)
        self.assertGreaterEqual(after['wsDrains'] - before['wsDrains'], 1)
        self.assertEqual(after['wsDropped'] - before['wsDropped'], 0)


class Tls(ContractCase):
    NAME = 'tls'

    @classmethod
    def env(cls):
        return TARGET.tls_env()

    def test_https_hello(self):
        res = self.get('/hello')
        self.assertEqual((res.status, res.text()), (200, 'hello'))


class GracefulShutdown(ContractCase):
    NAME = 'drain'
    # Request timeout off: the 3 s requests must outlive the base 3 s request timeout.
    ENV = {'PSBUN_DRAIN_TIMEOUT_MS': '10000', 'PSBUN_REQUEST_TIMEOUT_MS': '0'}

    def test_sigterm_drains_inflight(self):
        with ThreadPoolExecutor(10) as pool:
            futures = [pool.submit(Client(self.instance).get, '/slow?ms=3000') for _ in range(10)]
            time.sleep(0.5)
            self.instance.signal('SIGTERM')
            time.sleep(1)
            try:
                late = Client(self.instance, timeout=3).get('/hello')
                self.assertEqual(late.status, 503)
            except (ConnectionRefusedError, ConnectionResetError, harness.http.client.RemoteDisconnected):
                pass
            results = [f.result() for f in futures]
        self.assertEqual([(r.status, r.text()) for r in results], [(200, 'done')] * 10)
        self.assertEqual(self.instance.wait_exit(20), 0)
        self.assertIn('"msg":"shutdown complete"', self.instance.log_text())


class DrainTimeout(ContractCase):
    NAME = 'drain-timeout'
    ENV = {'PSBUN_DRAIN_TIMEOUT_MS': '2000', 'PSBUN_REQUEST_TIMEOUT_MS': '0'}

    def test_drain_timeout_forces_exit(self):
        threading.Thread(target=lambda: self._swallow(Client(self.instance, timeout=70).get, '/slow?ms=60000'),
                         daemon=True).start()
        time.sleep(0.5)
        self.instance.signal('SIGTERM')
        self.assertIsNotNone(self.instance.wait_exit(30))
        # Measured by the server's own log: console signal delivery and launcher exit reporting
        # add harness latency that is not the server's.
        records = {r['msg']: r for r in map(json.loads, (line for line in self.instance.log_text().splitlines()
                                                          if line.startswith('{')))}
        self.assertIn('drain timeout', records)
        begin = records['shutdown begin']['ts']
        end = records['shutdown complete']['ts']
        elapsed = (_parse_ts(end) - _parse_ts(begin))
        self.assertTrue(1.9 <= elapsed < 5, elapsed)

    @staticmethod
    def _swallow(fn, *args):
        try:
            fn(*args)
        except Exception:  # noqa: BLE001 - the connection is expected to be force-closed
            pass


class Sighup(ContractCase):
    NAME = 'sighup'

    def test_sighup_drains_and_exits(self):
        self.instance.signal('SIGHUP')
        self.assertEqual(self.instance.wait_exit(10), 0)
        self.assertIn('"msg":"shutdown complete"', self.instance.log_text())


class Supervisor(ContractCase):
    NAME = 'supervised'
    ENV = {'PSBUN_CONTRACT_CRASH': '1'}
    SUPERVISE = True

    def test_crash_restarts_within_2s(self):
        pid0 = self.instance.health()['pid']
        with self.assertRaises((ConnectionError, harness.http.client.HTTPException, OSError)):
            self.client.get('/__crash')
        deadline = time.monotonic() + 2
        health = None
        while time.monotonic() < deadline:
            try:
                health = self.instance.health()
                if health['pid'] != pid0:
                    break
            except (OSError, harness.http.client.HTTPException, ValueError):
                pass
            time.sleep(0.05)
        self.assertIsNotNone(health)
        self.assertNotEqual(health['pid'], pid0)
        self.assertEqual(health['restarts'], 1)
        self.instance.signal('SIGTERM')
        self.assertEqual(self.instance.wait_exit(40), 0)


class Reload(ContractCase):
    NAME = 'reload'

    def test_reload_swaps_handlers(self):
        self.assertEqual(self.get('/hello').text(), 'hello')
        self.assertEqual(self.client.get('/reload').status, 200)
        self.assertEqual(self.get('/hello').text(), 'reloaded')


class ShortLeak(ContractCase):
    NAME = 'leak'

    def _cancelled_stream(self):
        sock = raw_connect(self.instance)
        try:
            sock.sendall(b'GET /stream-forever HTTP/1.1\r\nHost: x\r\n\r\n')
            _, _, data = read_head(sock)
            while len(data) < 2048:
                data += sock.recv(4096)
        finally:
            sock.close()

    def _mixed(self, worker):
        client = Client(self.instance)
        conn = client.connection()
        requests = [('GET', '/hello', None), ('POST', '/echo', b'e' * 4096), ('GET', '/stream?kb=64', None),
                    ('GET', '/throw', None)]
        try:
            for i in range(225):
                method, path, body = requests[i % 4]
                try:
                    client.request(method, path, body=body, conn=conn)
                except (harness.http.client.RemoteDisconnected, ConnectionResetError, BrokenPipeError):
                    # Bun's idle timer ticks every 4 s: a keep-alive socket idle at that tick can be
                    # closed between two requests (both runtimes). Retry once on a new connection.
                    conn.close()
                    conn = client.connection()
                    client.request(method, path, body=body, conn=conn)
            for _ in range(25):
                self._cancelled_stream()
        finally:
            conn.close()

    def test_fds_return_to_baseline(self):
        for _ in range(3):  # warm lazily opened descriptors before the baseline
            self.client.get('/hello')
            self._cancelled_stream()
        time.sleep(2)
        baseline = self.instance.fd_count()
        with ThreadPoolExecutor(8) as pool:
            list(pool.map(self._mixed, range(8)))  # 8 x (225 + 25) = 2000 requests, 200 cancelled
        time.sleep(15)
        final = self.instance.fd_count()
        self.assertLessEqual(final, baseline + 4, (baseline, final))


if __name__ == '__main__':
    unittest.main()
