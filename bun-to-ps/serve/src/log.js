// psbun-serve structured logs: one JSON object per line. GPL-3.0-or-later.
// Callers never pass request headers, bodies or query strings.

// After an SSH drop stdout may be a dead pipe; an EPIPE must never throw.
process.stdout.on?.("error", () => {});

const LEVELS = { debug: 10, info: 20, warn: 30, error: 40 };

export function createLogger({ level = "info", write = (s) => process.stdout.write(s) } = {}, base = {}) {
  const threshold = LEVELS[level];
  const emit = (lvl) => (msg, fields) => {
    if (LEVELS[lvl] < threshold) return;
    write(JSON.stringify({ ts: new Date().toISOString(), level: lvl, msg, pid: process.pid, ...base, ...fields }) + "\n");
  };
  return {
    debug: emit("debug"),
    info: emit("info"),
    warn: emit("warn"),
    error: emit("error"),
    child: (fields) => createLogger({ level, write }, { ...base, ...fields }),
  };
}
