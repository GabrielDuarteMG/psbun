import { afterEach, expect, test } from "bun:test";
import { loadConfig } from "../src/config.js";
import { createLogger } from "../src/log.js";
import { createServer } from "../src/runtime.js";

const lines = [];
const log = createLogger({ level: "debug", write: (s) => lines.push(s) });
let handle;

function start(options, overrides = {}) {
  const config = { ...loadConfig({}), ...overrides };
  handle = createServer({ port: 0, hostname: "127.0.0.1", ...options }, config, log);
  return handle;
}
const url = (path) => new URL(path, handle.server.url);

afterEach(async () => {
  if (handle) await handle.shutdown("test");
  handle = undefined;
  lines.length = 0;
});

test("health is 200 with the documented keys", async () => {
  start({ fetch: () => new Response("x") });
  const res = await fetch(url("/healthz"));
  expect(res.status).toBe(200);
  const body = await res.json();
  for (const key of ["status", "pid", "uptimeS", "inflight", "websockets", "rssBytes", "loopLagMs", "fds",
    "aborted", "timeouts", "rejected", "restarts", "version", "platform"])
    expect(body).toHaveProperty(key);
  expect(body.status).toBe("ok");
  expect(body.pid).toBe(process.pid);
});

test("health works with routes only", async () => {
  start({ routes: { "/a": () => new Response("a") } });
  expect((await fetch(url("/healthz"))).status).toBe(200);
  expect(await (await fetch(url("/a"))).text()).toBe("a");
});

test("draining answers 503 draining", async () => {
  start({ fetch: async () => (await Bun.sleep(300), new Response("late")) });
  const inflight = fetch(url("/slow"));
  await Bun.sleep(50);
  const done = handle.shutdown("test");
  const res = await handle.server.fetch(new Request(url("/x")));
  expect(res.status).toBe(503);
  expect(await res.json()).toEqual({ error: "draining" });
  expect(res.headers.get("retry-after")).toBe("1");
  expect(res.headers.get("connection")).toBe("close");
  expect(handle.draining).toBe(true);
  expect((await inflight).status).toBe(200);
  await done;
});

test("over maxInflight answers 503 overloaded and counts it", async () => {
  start({ fetch: () => new Response("x") }, { maxInflight: 0 });
  const res = await fetch(url("/x"));
  expect(res.status).toBe(503);
  expect(await res.json()).toEqual({ error: "overloaded" });
  expect(handle.stats().rejected).toBe(1);
});

test("requestTimeoutMs gives 504 and counts the timeout", async () => {
  start({ fetch: async () => (await Bun.sleep(200), new Response("late")) }, { requestTimeoutMs: 50 });
  const res = await fetch(url("/x"));
  expect(res.status).toBe(504);
  const body = await res.json();
  expect(body.error).toBe("request_timeout");
  expect(body.requestId).toBe(res.headers.get("x-request-id"));
  expect(handle.stats().timeouts).toBe(1);
  await Bun.sleep(250);
  expect(lines.join("")).toContain('"msg":"late completion"');
});

test("valid x-request-id is echoed, invalid replaced", async () => {
  start({ fetch: () => new Response("x") });
  const ok = await fetch(url("/x"), { headers: { "x-request-id": "abc-1.2_3" } });
  expect(ok.headers.get("x-request-id")).toBe("abc-1.2_3");
  const bad = await fetch(url("/x"), { headers: { "x-request-id": "bad id!" } });
  expect(bad.headers.get("x-request-id")).toMatch(/^[0-9a-f-]{36}$/);
});

test("throwing handler gives Bun's 500 and the process keeps serving", async () => {
  const child = Bun.spawn([process.execPath, `${import.meta.dir}/fixtures/throw-server.js`], { stdout: "pipe", stderr: "pipe" });
  try {
    const reader = child.stdout.getReader();
    let text = "";
    while (!text.includes("\n")) text += new TextDecoder().decode((await reader.read()).value);
    const base = text.trim();
    for (const path of ["/throw", "/throw-async"]) {
      const res = await fetch(new URL(path, base));
      expect(res.status).toBe(500);
      expect(await res.text()).toBe("Something went wrong!");
    }
    expect(await (await fetch(new URL("/ok", base))).text()).toBe("alive");
    expect(child.exitCode).toBeNull();
  } finally {
    child.kill();
    await child.exited;
  }
  expect(await new Response(child.stderr).text()).toContain('"msg":"request failed"');
});

test("user error handler still decides the response", async () => {
  start({ fetch: () => Promise.reject(new Error("nope")), error: (e) => new Response(`handled ${e.message}`, { status: 502 }) });
  const res = await fetch(url("/x"));
  expect(res.status).toBe(502);
  expect(await res.text()).toBe("handled nope");
});

test("shutdown drains an in-flight request", async () => {
  start({ fetch: async () => (await Bun.sleep(300), new Response("done")) }, { drainTimeoutMs: 5000 });
  const inflight = fetch(url("/x"));
  await Bun.sleep(50);
  await handle.shutdown("test");
  const res = await inflight;
  expect(res.status).toBe(200);
  expect(await res.text()).toBe("done");
  expect(lines.join("")).toContain('"msg":"shutdown complete"');
  expect(lines.join("")).not.toContain("drain timeout");
});

test("shutdown force-closes after drainTimeoutMs", async () => {
  start({ fetch: async () => (await Bun.sleep(5000), new Response("never")) }, { drainTimeoutMs: 50, requestTimeoutMs: 0 });
  const inflight = fetch(url("/x")).then((r) => r.status, () => "closed");
  await Bun.sleep(50);
  const t0 = performance.now();
  await handle.shutdown("test");
  expect(performance.now() - t0).toBeLessThan(2000);
  expect(await inflight).toBe("closed");
  expect(lines.join("")).toContain('"msg":"drain timeout"');
});

test("shutdown is idempotent", async () => {
  start({ fetch: () => new Response("x") });
  expect(handle.shutdown("a")).toBe(handle.shutdown("b"));
});

test("reload swaps handlers and keeps the wrapper", async () => {
  start({ fetch: () => new Response("one") });
  handle.reload({ fetch: () => new Response("two") });
  const res = await fetch(url("/x"));
  expect(await res.text()).toBe("two");
  expect(res.headers.get("x-request-id")).toBeTruthy();
});

test("per-method route objects are wrapped, static Responses are not", async () => {
  start({ routes: { "/m": { GET: () => new Response("get") }, "/s": new Response("static") } });
  const m = await fetch(url("/m"));
  expect(await m.text()).toBe("get");
  expect(m.headers.get("x-request-id")).toBeTruthy();
  const s = await fetch(url("/s"));
  expect(await s.text()).toBe("static");
  expect(s.headers.get("x-request-id")).toBeNull();
});

test("rss unavailable (psbun) reports null and keeps serving", async () => {
  const original = process.memoryUsage.rss;
  process.memoryUsage.rss = () => {
    throw new Error("Failed to get memory usage");
  };
  try {
    start({ fetch: () => new Response("x") }, { monitorIntervalMs: 100 });
    await Bun.sleep(250);
    const body = await (await fetch(url("/healthz"))).json();
    expect(body.rssBytes).toBeNull();
    expect(await (await fetch(url("/x"))).text()).toBe("x");
    expect(lines.join("")).toContain("rss unavailable");
  } finally {
    process.memoryUsage.rss = original;
  }
});
