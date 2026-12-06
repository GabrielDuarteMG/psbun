"""psbun-serve SSH drop behaviour. Skipped unless SSH_TEST_TARGET is set:

  SSH_TEST_TARGET=ps5 PS5_HOST=<console> python3 -m unittest contract/test_ssh.py -v
  SSH_TEST_TARGET=user@host python3 -m unittest contract/test_ssh.py -v   (Linux, ref Bun on PATH there)

detached_survives_drop: start --detach over SSH, kill ssh abruptly, the server keeps serving.
foreground_drop: a foreground server dies with the session (SIGHUP on Linux, launcher SIGKILL on PS5).
SPDX-License-Identifier: GPL-3.0-or-later
"""
from __future__ import annotations

import os
import re
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import harness  # noqa: E402

TARGET = os.environ.get('SSH_TEST_TARGET', '')
PS5 = TARGET == 'ps5'
SERVE = harness.SERVE


def ssh_argv():
    if PS5:
        key = os.path.expanduser(os.environ.get('PS5_SSH_KEY', '~/.ssh/id_ed25519'))
        return ['ssh', '-T', '-p', os.environ.get('PS5_SSH_PORT', '2222'), '-i', key,
                '-o', 'BatchMode=yes', f'ps5term@{os.environ["PS5_HOST"]}']
    return ['ssh', '-T', '-o', 'BatchMode=yes', TARGET]


class Remote:
    """How to run psbun-serve commands in an SSH session on the target."""

    def __init__(self):
        if PS5:
            self.host, self.port = os.environ['PS5_HOST'], 8787
            self.prefix = (f'run {harness.REMOTE_BUN} --env-file={harness.REMOTE}/ssh.env')
            self.serve = harness.REMOTE
        else:
            self.host, self.port = TARGET.rsplit('@', 1)[-1], 18787
            state = os.path.join(os.environ.get('TMPDIR', tempfile.gettempdir()), 'psbun-ssh')
            self.prefix = f'cd {SERVE} && PSBUN_PORT={self.port} PSBUN_STATE_DIR={state} bun'
            self.serve = str(SERVE)

    def command(self, *args):
        return f'{self.prefix} {" ".join(args)}'


def prepare_ps5():
    console = harness._console()
    window = console.TestWindow(console.LOCK)
    window.__enter__()
    try:
        console.require_daemons()
        for rel in harness.UPLOADS:
            console.upload(SERVE / rel, f'{harness.REMOTE}/{rel}')
        local = harness.OUT / 'ssh.env'
        harness.OUT.mkdir(parents=True, exist_ok=True)
        local.write_text(f'PSBUN_PORT=8787\nPSBUN_BUN_PATH={harness.REMOTE_BUN}\n'
                         f'PSBUN_STATE_DIR={harness.REMOTE}/state\n')
        console.upload(local, f'{harness.REMOTE}/ssh.env')
    except BaseException:
        window.__exit__(None, None, None)
        raise
    return window


def health(remote, timeout=3):
    instance = harness.Instance('ssh', remote.host, remote.port)
    try:
        res = harness.Client(instance, timeout=timeout).get('/healthz')
        return res.json() if res.status == 200 else None
    except (OSError, harness.http.client.HTTPException, ValueError):
        return None


def wait_for(predicate, timeout, step=0.5):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        value = predicate()
        if value:
            return value
        time.sleep(step)
    return None


def run_session(commands: str, timeout=180):
    return subprocess.run(ssh_argv(), input=commands, capture_output=True, text=True, timeout=timeout)


@unittest.skipUnless(TARGET, 'set SSH_TEST_TARGET=ps5 or user@host')
class SshDrop(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.window = prepare_ps5() if PS5 else None
        cls.remote = Remote()

    @classmethod
    def tearDownClass(cls):
        if cls.window:
            cls.window.__exit__(None, None, None)

    def open_session(self, command):
        proc = subprocess.Popen(ssh_argv(), stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, text=True)
        proc.stdin.write(command + '\n')
        proc.stdin.flush()
        return proc

    def test_detached_survives_drop(self):
        r = self.remote
        proc = self.open_session(r.command(f'{r.serve}/src/cli.js', 'start', '--detach', f'{r.serve}/example/index.js'))
        started = None
        deadline = time.monotonic() + 120
        while time.monotonic() < deadline and not started:
            line = proc.stdout.readline()
            if not line:
                break
            started = re.search(r'started pid=(\d+)', line)
        self.assertIsNotNone(started, 'start --detach did not report started')
        before = health(r)
        self.assertIsNotNone(before)
        proc.kill()  # abrupt drop of the SSH client
        proc.wait(10)
        time.sleep(5)
        after = health(r)
        self.assertIsNotNone(after, 'server died with the SSH session')
        self.assertEqual(after['pid'], before['pid'])
        status = run_session(r.command(f'{r.serve}/src/cli.js', 'status') + '\nexit\n')
        self.assertIn('"status":"ok"', status.stdout)
        stop = run_session(r.command(f'{r.serve}/src/cli.js', 'stop') + '\nexit\n')
        self.assertIn('stopped pid', stop.stdout)
        self.assertTrue(wait_for(lambda: health(r) is None, 30), 'health still answers after stop')

    def test_foreground_drop(self):
        r = self.remote
        proc = self.open_session(r.command(f'{r.serve}/example/index.js'))
        self.assertTrue(wait_for(lambda: health(r), 90), 'foreground server did not come up')
        proc.kill()
        proc.wait(10)
        # Linux: sshd hangs up the session (SIGHUP); PS5: the launcher SIGKILLs the program.
        self.assertTrue(wait_for(lambda: health(r) is None, 30),
                        'foreground server survived the drop; use start --detach, systemd or tmux')


if __name__ == '__main__':
    unittest.main()
