// psbun-serve runtime: upstream Bun.serve plus drain, health, limits, timeouts and request logs.
// GPL-3.0-or-later.
import { fstatSync, readdirSync } from "node:fs";

const REQUEST_ID = /^[A-Za-z0-9._-]{1,128}$/;
const json = (status, body, extra) =>
  new Response(JSON.stringify(body), { status, headers: { "content-type": "application/json", ...extra } });

// Open descriptors. Linux: /proc/self/fd. Elsewhere (psbun: /dev/fd without fdescfs shows only
// 0-2) an fstat scan of 0..limit, about 3 ms for 1088 descriptors on the PS5.
function countFds(limit) {
  if (process.platform === "linux") {
    try {
      return readdirSync("/proc/self/fd").length - 1; // minus the descriptor readdir itself opened
    } catch {
      return null;
    }
  }
  let open = 0;
  for (let fd = 0; fd < limit; fd++) {
    try {
      fstatSync(fd);
      open++;
    } catch {}
  }
  return open;
}

// psbun: process.memoryUsage.rss() fails with ENOMEM (sysctl KERN_PROC_PID into the SDK's
// kinfo_proc). Like fds, rss is then reported as null and the memory limit cannot trigger.
function readRss() {
  try {
    return process.memoryUsage.rss();
  } catch {
    return null;
  }
}

export function createServer(options, config, log) {
  const startedAt = Date.now();
  const counters = { aborted: 0, timeouts: 0, rejected: 0 };
  const sample = { loopLagMs: 0, rssBytes: readRss(), fds: countFds(config.maxFds + 64) };
  if (sample.rssBytes === null) log.warn("rss unavailable, memory limit disabled");
  let draining = false;
  let shutdownPromise = null;
  let server;

  const health = () => ({
    status: draining ? "draining" : "ok",
    pid: process.pid,
    uptimeS: Math.floor((Date.now() - startedAt) / 1000),
    inflight: server.pendingRequests,
    websockets: server.pendingWebSockets,
    rssBytes: sample.rssBytes,
    loopLagMs: sample.loopLagMs,
    fds: sample.fds,
    ...counters,
    restarts: Number(process.env.PSBUN_RESTARTS || 0),
    version: Bun.version,
    platform: process.platform,
  });

  const wrap = (handler) =>
    async function psbunHandler(req, srv) {
      if (draining) return json(503, { error: "draining" }, { connection: "close", "retry-after": "1" });
      const url = new URL(req.url);
      if (config.healthPath && url.pathname === config.healthPath && (req.method === "GET" || req.method === "HEAD"))
        return json(draining ? 503 : 200, health());
      if (server.pendingRequests > config.maxInflight || (sample.fds !== null && sample.fds > config.maxFds)) {
        counters.rejected++;
        return json(503, { error: "overloaded" }, { "retry-after": "1" });
      }
      const incoming = req.headers.get("x-request-id");
      const id = incoming && REQUEST_ID.test(incoming) ? incoming : crypto.randomUUID();
      const started = performance.now();
      req.signal.addEventListener(
        "abort",
        () => {
          counters.aborted++;
          log.debug("request aborted", { id });
        },
        { once: true },
      );
      let res;
      try {
        const result = Promise.resolve().then(() => handler.call(this, req, srv));
        if (config.requestTimeoutMs > 0) {
          let timer;
          const timeout = new Promise((resolve) => {
            timer = setTimeout(() => resolve(TIMED_OUT), config.requestTimeoutMs);
          });
          res = await Promise.race([result, timeout]);
          clearTimeout(timer);
          if (res === TIMED_OUT) {
            counters.timeouts++;
            log.warn("request timeout", { id, path: url.pathname });
            result.then(
              () => log.debug("late completion", { id }),
              (err) => log.debug("late completion", { id, err: String(err) }),
            );
            res = json(504, { error: "request_timeout", requestId: id });
          }
        } else {
          res = await result;
        }
      } catch (err) {
        log.error("request failed", { id, err: String(err) });
        throw err;
      }
      if (res instanceof Response) {
        try {
          res.headers.set("x-request-id", id);
        } catch {}
      }
      log.info("request", {
        id,
        method: req.method,
        path: url.pathname,
        status: res?.status,
        durMs: Math.round((performance.now() - started) * 10) / 10,
      });
      return res;
    };

  const wrapRoutes = (routes) => {
    const out = {};
    for (const [path, value] of Object.entries(routes ?? {})) {
      if (typeof value === "function") out[path] = wrap(value);
      else if (value && typeof value === "object" && !(value instanceof Response) && !(value instanceof Blob)) {
        const methods = {};
        for (const [method, handler] of Object.entries(value))
          methods[method] = typeof handler === "function" ? wrap(handler) : handler;
        out[path] = methods;
      } else out[path] = value; // static Response/HTML bypasses the wrapper
    }
    return out;
  };

  const build = (opts) => {
    const built = { ...opts };
    for (const key of ["port", "hostname", "idleTimeout", "maxRequestBodySize", "tls"])
      if (built[key] === undefined && config[key] !== undefined) built[key] = config[key];
    if (opts.fetch) built.fetch = wrap(opts.fetch);
    const routes = wrapRoutes(opts.routes);
    if (config.healthPath && !opts.fetch && !(config.healthPath in routes)) {
      const notFound = wrap(() => new Response("Not Found", { status: 404 }));
      routes[config.healthPath] = { GET: notFound, HEAD: notFound };
    }
    if (opts.routes || Object.keys(routes).length) built.routes = routes;
    return built;
  };

  server = Bun.serve(build(options));

  let last = performance.now();
  let overRss = 0;
  const monitor = setInterval(() => {
    const now = performance.now();
    sample.loopLagMs = Math.max(0, Math.round(now - last - config.monitorIntervalMs));
    last = now;
    if (sample.loopLagMs > 200) log.warn("event loop lag", { loopLagMs: sample.loopLagMs });
    sample.rssBytes = readRss();
    sample.fds = countFds(config.maxFds + 64);
    overRss = sample.rssBytes !== null && sample.rssBytes > config.maxRssBytes ? overRss + 1 : 0;
    if (overRss >= 3 && !draining) {
      log.error("memory limit", { rssBytes: sample.rssBytes, maxRssBytes: config.maxRssBytes });
      handle.exitCode = 75;
      handle.shutdown("memory").then(() => handle.onLimitExit?.(75));
    }
  }, config.monitorIntervalMs);
  monitor.unref();

  const handle = {
    server,
    exitCode: undefined,
    onLimitExit: undefined, // set by installSignalHandlers: exit after a limit-triggered shutdown
    get draining() {
      return draining;
    },
    shutdown(reason) {
      if (shutdownPromise) return shutdownPromise;
      draining = true;
      log.info("shutdown begin", { reason, inflight: server.pendingRequests });
      shutdownPromise = (async () => {
        let timer;
        const deadline = new Promise((resolve) => {
          timer = setTimeout(() => resolve("timeout"), config.drainTimeoutMs);
        });
        const result = await Promise.race([server.stop(false), deadline]);
        clearTimeout(timer);
        if (result === "timeout") {
          log.warn("drain timeout", { inflight: server.pendingRequests });
          await server.stop(true);
        }
        clearInterval(monitor);
        log.info("shutdown complete", { reason });
      })();
      return shutdownPromise;
    },
    reload(opts) {
      server.reload(build(opts));
    },
    stats: () => ({ ...counters, ...sample }),
  };
  return handle;
}

const TIMED_OUT = Symbol("timed out");
