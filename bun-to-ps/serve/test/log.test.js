import { expect, test } from "bun:test";
import { createLogger } from "../src/log.js";

function capture(level) {
  const lines = [];
  const log = createLogger({ level, write: (s) => lines.push(s) });
  return { log, lines };
}

test("one JSON line per record with ts, level, msg, pid and fields", () => {
  const { log, lines } = capture("info");
  log.info("listening", { url: "http://x/" });
  expect(lines).toHaveLength(1);
  expect(lines[0].endsWith("\n")).toBe(true);
  expect(lines[0].slice(0, -1).includes("\n")).toBe(false);
  const rec = JSON.parse(lines[0]);
  expect(rec).toMatchObject({ level: "info", msg: "listening", pid: process.pid, url: "http://x/" });
  expect(new Date(rec.ts).toISOString()).toBe(rec.ts);
});

test("records below the level are not written", () => {
  const { log, lines } = capture("warn");
  log.debug("a");
  log.info("b");
  log.warn("c");
  log.error("d");
  expect(lines.map((l) => JSON.parse(l).msg)).toEqual(["c", "d"]);
});

test("child merges fields", () => {
  const { log, lines } = capture("debug");
  log.child({ id: "r1" }).debug("x", { status: 200 });
  expect(JSON.parse(lines[0])).toMatchObject({ id: "r1", status: 200, level: "debug" });
});

test("request records carry no header values", async () => {
  const { loadConfig } = await import("../src/config.js");
  const { createServer } = await import("../src/runtime.js");
  const { log, lines } = capture("debug");
  const h = createServer({ port: 0, hostname: "127.0.0.1", fetch: () => new Response("ok") }, loadConfig({}), log);
  try {
    await (await fetch(new URL("/p?secret=q", h.server.url), { headers: { authorization: "Bearer sekrit-token" } })).text();
  } finally {
    await h.shutdown("test");
  }
  const text = lines.join("");
  expect(text).toContain('"msg":"request"');
  expect(text).not.toContain("sekrit-token");
  expect(text).not.toContain("secret=q");
});
