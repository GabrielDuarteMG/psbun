import { afterEach, expect, test } from "bun:test";
import { createLogger } from "../src/log.js";
import { installSignalHandlers } from "../src/signals.js";

const lines = [];
const log = createLogger({ level: "debug", write: (s) => lines.push(s) });
let uninstall;

function fakeHandle() {
  const h = {
    calls: [],
    forced: 0,
    draining: false,
    exitCode: undefined,
    server: { stop: async (force) => force && h.forced++ },
    shutdown(reason) {
      h.calls.push(reason);
      h.draining = true;
      return (h.promise ??= Bun.sleep(20));
    },
  };
  return h;
}

function exitSpy() {
  const codes = [];
  let resolve;
  const next = new Promise((r) => (resolve = r));
  return { codes, next, exit: (code) => (codes.push(code), resolve(code)) };
}

afterEach(() => {
  uninstall?.();
  uninstall = undefined;
  lines.length = 0;
});

test("SIGTERM drains then exits 0", async () => {
  const h = fakeHandle();
  const spy = exitSpy();
  uninstall = installSignalHandlers(h, { ignoreSighup: false }, log, spy.exit);
  process.emit("SIGTERM", "SIGTERM");
  expect(await spy.next).toBe(0);
  expect(h.calls).toEqual(["SIGTERM"]);
});

test("exit code recorded on the handle wins", async () => {
  const h = fakeHandle();
  h.exitCode = 75;
  const spy = exitSpy();
  uninstall = installSignalHandlers(h, { ignoreSighup: false }, log, spy.exit);
  process.emit("SIGINT", "SIGINT");
  expect(await spy.next).toBe(75);
});

test("second signal while draining force-closes and exits 1", async () => {
  const h = fakeHandle();
  h.promise = new Promise(() => {}); // drain never ends
  const spy = exitSpy();
  uninstall = installSignalHandlers(h, { ignoreSighup: false }, log, spy.exit);
  process.emit("SIGTERM", "SIGTERM");
  process.emit("SIGINT", "SIGINT");
  expect(await spy.next).toBe(1);
  expect(h.forced).toBe(1);
});

test("SIGHUP drains unless ignoreSighup", async () => {
  const h = fakeHandle();
  const spy = exitSpy();
  uninstall = installSignalHandlers(h, { ignoreSighup: false }, log, spy.exit);
  process.emit("SIGHUP", "SIGHUP");
  expect(await spy.next).toBe(0);
  expect(h.calls).toEqual(["SIGHUP"]);
});

test("SIGHUP ignored when ignoreSighup", async () => {
  const h = fakeHandle();
  const spy = exitSpy();
  uninstall = installSignalHandlers(h, { ignoreSighup: true }, log, spy.exit);
  process.emit("SIGHUP", "SIGHUP");
  await Bun.sleep(50);
  expect(h.calls).toEqual([]);
  expect(spy.codes).toEqual([]);
  expect(lines.join("")).toContain('"msg":"sighup ignored"');
});

test("uncaught exception logs fatal, drains, exits 70", async () => {
  const h = fakeHandle();
  const spy = exitSpy();
  uninstall = installSignalHandlers(h, { ignoreSighup: false }, log, spy.exit);
  process.emit("uncaughtException", new Error("kaboom"));
  expect(await spy.next).toBe(70);
  expect(h.calls).toEqual(["fatal"]);
  expect(lines.join("")).toContain('"msg":"fatal"');
});

test("limit-triggered shutdown exits with the given code", () => {
  const h = fakeHandle();
  const spy = exitSpy();
  uninstall = installSignalHandlers(h, { ignoreSighup: false }, log, spy.exit);
  h.onLimitExit(75);
  expect(spy.codes).toEqual([75]);
});
