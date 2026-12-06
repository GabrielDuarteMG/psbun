// psbun-serve supervisor: restarts a crashed server with backoff, bounded to 10 restarts per
// rolling 60 s; forwards SIGINT/SIGTERM/SIGHUP. GPL-3.0-or-later.

const BACKOFF_MS = [250, 500, 1000, 2000];
const WINDOW_MS = 60000;
const MAX_RESTARTS = 10;

// history: timestamps (ms) of failed exits, newest last. Pure: decides the next restart.
export function nextRestart(history, now) {
  const recent = history.filter((at) => now - at < WINDOW_MS).length;
  return {
    limit: recent > MAX_RESTARTS,
    delayMs: BACKOFF_MS[Math.min(Math.max(recent - 1, 0), BACKOFF_MS.length - 1)],
  };
}

export async function runSupervised({ bunPath, args, env = process.env, log, drainTimeoutMs, exit = process.exit }) {
  const history = [];
  let stopping = false;
  let child = null;
  let killTimer = null;
  let restarts = 0;

  const forward = (sig) => () => {
    stopping = true;
    if (!child) return;
    log.info("forwarding signal", { signal: sig, child: child.pid });
    child.kill(sig);
    killTimer ??= setTimeout(() => {
      log.warn("child did not stop, killing", { child: child?.pid });
      child?.kill("SIGKILL");
    }, drainTimeoutMs + 5000);
  };
  const handlers = ["SIGINT", "SIGTERM", "SIGHUP"].map((sig) => [sig, forward(sig)]);
  for (const [sig, fn] of handlers) process.on(sig, fn);
  const done = (code) => {
    for (const [sig, fn] of handlers) process.off(sig, fn);
    clearTimeout(killTimer);
    return exit(code);
  };

  for (;;) {
    // detached: a terminal Ctrl-C reaches only the supervisor, which forwards exactly one signal.
    // It is a no-op on the PS5 (bun-spawn.cpp), where there is no terminal.
    child = Bun.spawn([bunPath, ...args], {
      stdio: ["inherit", "inherit", "inherit"],
      env: { ...env, PSBUN_RESTARTS: String(restarts) },
      detached: true,
    });
    log.info("child started", { child: child.pid, restarts });
    await child.exited;
    const { exitCode: code, signalCode: signal } = child;
    child = null;
    if (stopping) return done(code ?? 0);
    if (code === 0) return done(0);
    const now = Date.now();
    history.push(now);
    const next = nextRestart(history, now);
    if (next.limit) {
      log.error("restart limit", { restarts: history.length });
      return done(1);
    }
    log.warn("child exited", { code, signal, restartInMs: next.delayMs });
    await Bun.sleep(next.delayMs);
    if (stopping) return done(0);
    restarts++;
  }
}
