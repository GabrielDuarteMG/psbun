"""psbun-serve contract harness: one test suite, two targets.

CONTRACT_TARGET=ref    reference Bun on this host (BUN_REF, default build/bun-ref/bin/bun or bun)
CONTRACT_TARGET=psbun  psbun on the PS5 through tools/dev/ps5_bun_console (PS5_HOST)

Console writes stay under /data/ps5term-dev/serve/; only PIDs this run started are signalled.
SPDX-License-Identifier: GPL-3.0-or-later
"""
from __future__ import annotations

import hashlib
import http.client
import json
import os
import re
import shutil
import signal as signal_module
import socket
import ssl
import subprocess
import sys
import threading
import time
from pathlib import Path

SERVE = Path(__file__).resolve().parents[1]
BUNTOPS = SERVE.parent
OUT = BUNTOPS / 'build/serve-contract'
TARGET = os.environ.get('CONTRACT_TARGET', 'ref')
REMOTE = '/data/ps5term-dev/serve'
REMOTE_BUN = '/data/ps5term-dev/bun.elf'
UPLOADS = [*(f'src/{p.name}' for p in sorted((SERVE / 'src').glob('*.js'))),
           'example/index.js', 'contract/fixture.js', 'contract/worker.js']

BASE_ENV = {
    'PSBUN_IDLE_TIMEOUT_S': '4',
    'PSBUN_MAX_BODY_BYTES': '1048576',
    'PSBUN_REQUEST_TIMEOUT_MS': '3000',
    'NODE_ENV': 'production',
    'PSBUN_LOG_LEVEL': 'debug',
}


def bun_ref() -> str:
    explicit = os.environ.get('BUN_REF')
    if explicit:
        return explicit
    local = BUNTOPS / 'build/bun-ref/bin/bun'
    return str(local) if local.exists() else (shutil.which('bun') or 'bun')


def tls_pair() -> tuple[Path, Path]:
    """Self-signed pair generated once per run; never committed (build/ is ignored)."""
    folder = OUT / 'tls'
    cert, key = folder / 'cert.pem', folder / 'key.pem'
    if not cert.exists() or time.time() - cert.stat().st_mtime > 3600:
        folder.mkdir(parents=True, exist_ok=True)
        subprocess.run(['openssl', 'req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-days', '1',
                        '-subj', '/CN=psbun-test', '-addext', 'subjectAltName=DNS:localhost,IP:127.0.0.1',
                        '-keyout', str(key), '-out', str(cert)],
                       check=True, capture_output=True)
    return cert, key


# ---------------------------------------------------------------- observation recorder

RESULTS: dict[str, dict] = {}
_OBSERVED_HEADERS = ('content-type', 'content-length', 'transfer-encoding', 'connection', 'location')


def observe(test_id: str, response: 'Response', hash_body: bool = True) -> None:
    headers = {name: response.header(name) for name in _OBSERVED_HEADERS}
    headers['set-cookie'] = response.headers_all('set-cookie')
    if not hash_body:  # host-dependent body (addresses, ports, stack paths): its length is too
        headers['content-length'] = None
    RESULTS.setdefault(test_id, {'passed': False, 'observed': []})['observed'].append({
        'status': response.status,
        'headers': headers,
        'body_sha256': hashlib.sha256(response.body).hexdigest() if hash_body else None,
    })


def record_result(test_id: str, passed: bool) -> None:
    RESULTS.setdefault(test_id, {'passed': False, 'observed': []})['passed'] = passed


def write_results(version: str) -> Path:
    OUT.mkdir(parents=True, exist_ok=True)
    path = OUT / f'{TARGET}.json'
    path.write_text(json.dumps({'bunVersion': version, 'results': RESULTS}, indent=1, sort_keys=True))
    return path


# ---------------------------------------------------------------- HTTP client

class Response:
    def __init__(self, status, reason, headers, body):
        self.status, self.reason, self.headers, self.body = status, reason, headers, body

    def header(self, name):
        values = self.headers_all(name)
        return ', '.join(values) if values else None

    def headers_all(self, name):
        return [v for k, v in self.headers if k.lower() == name]

    def text(self):
        return self.body.decode('utf-8', 'replace')

    def json(self):
        return json.loads(self.body)


class Client:
    def __init__(self, instance, timeout=30):
        self.instance, self.timeout = instance, timeout

    def connection(self):
        host, port = self.instance.host, self.instance.port
        if self.instance.scheme == 'https':
            context = ssl.create_default_context(cafile=str(self.instance.cafile))
            context.check_hostname = False
            return http.client.HTTPSConnection(host, port, timeout=self.timeout, context=context)
        return http.client.HTTPConnection(host, port, timeout=self.timeout)

    def request(self, method, path, body=None, headers=None, conn=None, encode_chunked=False):
        own = conn is None
        conn = conn or self.connection()
        try:
            conn.request(method, path, body=body, headers=headers or {}, encode_chunked=encode_chunked)
            res = conn.getresponse()
            data = res.read()
            return Response(res.status, res.reason, res.getheaders(), data)
        finally:
            if own:
                conn.close()

    def get(self, path, **kw):
        return self.request('GET', path, **kw)


# ---------------------------------------------------------------- instances

def wait_health(instance, timeout):
    deadline = time.monotonic() + timeout
    client = Client(instance, timeout=3)
    last = None
    while time.monotonic() < deadline:
        try:
            res = client.get('/healthz')
            if res.status == 200:
                return res.json()
            last = f'status {res.status}'
        except (OSError, http.client.HTTPException) as error:
            last = repr(error)
        time.sleep(0.2)
    raise TimeoutError(f'{instance.name}: /healthz not ready after {timeout}s ({last})\n{instance.log_text()[-4000:]}')


class Instance:
    scheme = 'http'
    cafile = None

    def __init__(self, name, host, port):
        self.name, self.host, self.port = name, host, port
        self.pid = None

    @property
    def base_url(self):
        return f'{self.scheme}://{self.host}:{self.port}'

    def health(self):
        return Client(self, timeout=5).get('/healthz').json()


class RefInstance(Instance):
    def __init__(self, name, port, env, supervise):
        super().__init__(name, '127.0.0.1', port)
        OUT.joinpath('logs').mkdir(parents=True, exist_ok=True)
        self.log_path = OUT / 'logs' / f'{name}.log'
        self.env = env
        argv = ([bun_ref(), 'src/cli.js', 'run', '--supervise', 'contract/fixture.js'] if supervise
                else [bun_ref(), 'contract/fixture.js'])
        self.log_file = open(self.log_path, 'wb')
        self.proc = subprocess.Popen(argv, cwd=SERVE, env=env, stdout=self.log_file, stderr=subprocess.STDOUT)
        self.top_pid = self.proc.pid

    def signal(self, name):
        os.kill(self.top_pid, getattr(signal_module, name))

    def wait_exit(self, timeout):
        try:
            return self.proc.wait(timeout)
        except subprocess.TimeoutExpired:
            return None

    def log_text(self):
        self.log_file.flush()
        return self.log_path.read_text(errors='replace')

    def fd_count(self):
        return self.health()['fds']

    def stop(self):
        if self.proc.poll() is None:
            self.signal('SIGTERM')
            if self.wait_exit(40) is None:
                self.proc.kill()
                self.proc.wait(5)
        self.log_file.close()


class RefTarget:
    name = 'ref'
    next_port = int(os.environ.get('PSBUN_PORT', '18787'))

    def setup(self):
        pass

    def teardown(self):
        pass

    def version(self):
        return subprocess.run([bun_ref(), '--version'], capture_output=True, text=True).stdout.strip()

    def start(self, name, env_overrides=None, supervise=False):
        port = RefTarget.next_port
        RefTarget.next_port += 1
        env = {**os.environ, **BASE_ENV, 'PSBUN_PORT': str(port),
               'PSBUN_STATE_DIR': str(OUT / 'state' / name), **(env_overrides or {})}
        instance = RefInstance(name, port, env, supervise)
        if env.get('PSBUN_TLS_CERT_FILE'):
            instance.scheme, instance.cafile = 'https', env['PSBUN_TLS_CERT_FILE']
        try:
            instance.pid = wait_health(instance, 15)['pid']
        except Exception:
            instance.stop()
            raise
        return instance

    def cli(self, instance, *args):
        return subprocess.run([bun_ref(), 'src/cli.js', *args], cwd=SERVE, env=instance.env,
                              capture_output=True, text=True, timeout=120)

    def tls_env(self):
        cert, key = tls_pair()
        return {'PSBUN_TLS_CERT_FILE': str(cert), 'PSBUN_TLS_KEY_FILE': str(key)}


def _console():
    sys.path.insert(0, str(BUNTOPS))
    from tools.dev import ps5_bun_console  # noqa: WPS433 - console harness only when targeted
    return ps5_bun_console


class Ps5Instance(Instance):
    def __init__(self, name, console, detached):
        super().__init__(name, console.console_addr(), 8787)
        self.console, self.detached = console, detached
        self.result, self.thread, self.supervisor_pid = None, None, None
        self.output = ''

    def signal(self, name):
        target = self.supervisor_pid if self.detached else self.pid
        self.console.shell(f'kill -s {name.removeprefix("SIG")} {target}')

    def wait_exit(self, timeout):
        if self.detached:
            deadline = time.monotonic() + timeout
            while time.monotonic() < deadline:
                if self.supervisor_pid not in self.console.processes():
                    return 0
                time.sleep(0.5)
            return None
        self.thread.join(timeout)
        if self.thread.is_alive():
            return None
        status = self.result[0] if self.result else 'failed'
        match = re.match(r'exit=(\d+)', status)
        return int(match.group(1)) if match else -1

    def log_text(self):
        if self.result:
            return self.result[1]
        return self.output

    def fd_count(self):
        # shsrv's procstat prints nothing for -f; health counts descriptors in-process (fstat scan).
        return self.health()['fds']

    def rss_bytes(self):
        """RSS from shsrv `ps` ("Memory (MiB)" first value): psbun's process.memoryUsage fails."""
        for line in self.console.shell('ps').splitlines():
            fields = line.split()
            if fields and fields[0] == str(self.pid) and '/' in fields:
                return int(float(fields[fields.index('/') - 1]) * 1048576)
        return None

    def stop(self):
        if self.detached:
            if self.supervisor_pid in self.console.processes():
                self.signal('SIGTERM')
                if self.wait_exit(45) is None:
                    self.console.shell(f'kill -9 {self.supervisor_pid}')
            return
        if self.thread.is_alive():
            if self.pid in self.console.processes():
                self.signal('SIGTERM')
            if self.wait_exit(45) is None:
                self.console.shell(f'kill -9 {self.pid}')
                self.thread.join(70)


class Ps5Target:
    name = 'psbun'

    def __init__(self):
        self.console = _console()
        self.window = None
        self.uploaded = False

    def setup(self):
        self.window = self.console.TestWindow(self.console.LOCK)
        self.window.__enter__()
        self.console.require_daemons()

    def teardown(self):
        if self.window:
            self.window.__exit__(None, None, None)

    def version(self):
        return 'psbun ' + os.environ.get('PSBUN_VERSION', '1.4.5')

    def upload_tree(self):
        if self.uploaded:
            return
        for rel in UPLOADS:
            self.console.upload(SERVE / rel, f'{REMOTE}/{rel}')
        self.uploaded = True

    def write_env(self, name, env):
        OUT.mkdir(parents=True, exist_ok=True)
        local = OUT / f'{name}.env'
        local.write_text(''.join(f'{k}={v}\n' for k, v in env.items()))
        remote = f'{REMOTE}/contract/{name}.env'
        self.console.upload(local, remote)
        return remote

    def start(self, name, env_overrides=None, supervise=False):
        self.upload_tree()
        env = {**BASE_ENV, 'PSBUN_PORT': '8787', 'PSBUN_BUN_PATH': REMOTE_BUN,
               'PSBUN_STATE_DIR': f'{REMOTE}/state', **(env_overrides or {})}
        env_file = self.write_env(name, env)
        instance = Ps5Instance(name, self.console, detached=supervise)
        if env.get('PSBUN_TLS_CERT_FILE'):
            instance.scheme, instance.cafile = 'https', OUT / 'tls/cert.pem'
        if supervise:
            status, output, lines = self.console.launch(
                REMOTE_BUN, [f'--env-file={env_file}', f'{REMOTE}/src/cli.js', 'start', '--detach',
                             f'{REMOTE}/contract/fixture.js'], timeout=120)
            match = re.search(r'started pid=(\d+)', output)
            if status != 'exit=0' or not match:
                raise RuntimeError(f'{name}: start --detach failed ({status})\n{output}\n' + '\n'.join(lines))
            instance.supervisor_pid = int(match.group(1))
            instance.output = output
        else:
            def run():
                try:
                    instance.result = self.console.launch(
                        REMOTE_BUN, [f'--env-file={env_file}', f'{REMOTE}/contract/fixture.js'], timeout=900)
                except Exception as error:  # ConsoleStop on timeout: harness killed only own PIDs
                    instance.result = ('failed', str(error), [])
            instance.thread = threading.Thread(target=run, daemon=True)
            instance.thread.start()
        try:
            instance.pid = wait_health(instance, 60)['pid']
        except Exception:
            instance.stop()
            raise
        return instance

    def cli(self, instance, *args):
        env_file = f'{REMOTE}/contract/{instance.name}.env'
        status, output, _ = self.console.launch(REMOTE_BUN, [f'--env-file={env_file}', f'{REMOTE}/src/cli.js', *args],
                                                timeout=120)
        match = re.match(r'exit=(\d+)', status)
        return subprocess.CompletedProcess(args, int(match.group(1)) if match else -1, output, '')

    def tls_env(self):
        cert, key = tls_pair()
        self.console.upload(cert, f'{REMOTE}/tls/cert.pem')
        self.console.upload(key, f'{REMOTE}/tls/key.pem')
        return {'PSBUN_TLS_CERT_FILE': f'{REMOTE}/tls/cert.pem', 'PSBUN_TLS_KEY_FILE': f'{REMOTE}/tls/key.pem'}


def make_target():
    if TARGET == 'ref':
        return RefTarget()
    if TARGET == 'psbun':
        return Ps5Target()
    raise ValueError(f'CONTRACT_TARGET must be ref or psbun, got {TARGET!r}')


# ---------------------------------------------------------------- raw socket helpers

def raw_connect(instance, rcvbuf=None, timeout=10):
    sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    if rcvbuf:
        sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, rcvbuf)
    sock.settimeout(timeout)
    sock.connect((instance.host, instance.port))
    return sock


def read_head(sock):
    """Reads up to the end of the response head; returns (status, headers dict, leftover body)."""
    data = b''
    while b'\r\n\r\n' not in data:
        chunk = sock.recv(65536)
        if not chunk:
            raise ConnectionError('closed before response head')
        data += chunk
    head, rest = data.split(b'\r\n\r\n', 1)
    lines = head.decode('latin-1').split('\r\n')
    status = int(lines[0].split()[1])
    headers = {}
    for line in lines[1:]:
        key, _, value = line.partition(':')
        headers[key.strip().lower()] = value.strip()
    return status, headers, rest


def decode_chunked(data: bytes) -> bytes:
    out, pos = bytearray(), 0
    while True:
        end = data.index(b'\r\n', pos)
        size = int(data[pos:end].split(b';')[0], 16)
        pos = end + 2
        if size == 0:
            return bytes(out)
        out += data[pos:pos + size]
        pos += size + 2
