// psbun-serve signal handling: graceful drain on SIGINT/SIGTERM/SIGHUP, force on a second
// signal, drain-and-exit on fatal JS errors. GPL-3.0-or-later.

export function installSignalHandlers(handle, config, log, exit = process.exit) {
  const listeners = [];
  const on = (event, fn) => {
    process.on(event, fn);
    listeners.push([event, fn]);
  };

  const drain = (sig) => {
    if (handle.draining) {
      if (sig === "SIGHUP") return;
      log.warn("forced stop", { signal: sig });
      Promise.resolve(handle.server.stop(true)).finally(() => exit(1));
      return;
    }
    log.info("signal", { signal: sig });
    handle.shutdown(sig).then(() => exit(handle.exitCode ?? 0));
  };

  on("SIGINT", () => drain("SIGINT"));
  on("SIGTERM", () => drain("SIGTERM"));
  if (config.ignoreSighup) on("SIGHUP", () => log.info("sighup ignored"));
  else on("SIGHUP", () => drain("SIGHUP"));

  const fatal = (err) => {
    log.error("fatal", { err: String(err?.stack ?? err) });
    if (handle.draining) return;
    handle.exitCode = 70;
    handle.shutdown("fatal").finally(() => exit(70));
  };
  on("uncaughtException", fatal);
  on("unhandledRejection", fatal);

  handle.onLimitExit = (code) => exit(code);

  return () => {
    for (const [event, fn] of listeners) process.off(event, fn);
    handle.onLimitExit = undefined;
  };
}
