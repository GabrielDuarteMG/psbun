import { afterEach, expect, test } from "bun:test";
import { createWorkerPool, OverloadedError, TimeoutError } from "../src/offload.js";

const url = new URL("./fixtures/busy-worker.js", import.meta.url).href;
let pool;
afterEach(() => pool?.close());

test("returns the worker result", async () => {
  pool = createWorkerPool({ url, size: 1, timeoutMs: 2000 });
  expect(await pool.run({ ms: 10, value: 7 })).toEqual({ done: true, value: 7 });
});

test("worker errors reject the run", async () => {
  pool = createWorkerPool({ url, size: 1, timeoutMs: 2000 });
  await expect(pool.run({ fail: "bad input" })).rejects.toThrow("bad input");
});

test("timeout terminates the worker, rejects and the slot keeps working", async () => {
  pool = createWorkerPool({ url, size: 1, timeoutMs: 100 });
  await expect(pool.run({ ms: 2000 })).rejects.toBeInstanceOf(TimeoutError);
  await Bun.sleep(150);
  expect(await pool.run({ ms: 1, value: 1 })).toEqual({ done: true, value: 1 });
});

test("full queue rejects with OverloadedError", async () => {
  pool = createWorkerPool({ url, size: 1, timeoutMs: 2000, maxQueue: 1 });
  const first = pool.run({ ms: 200, value: 1 });
  const second = pool.run({ ms: 1, value: 2 });
  await expect(pool.run({ ms: 1 })).rejects.toBeInstanceOf(OverloadedError);
  expect(await first).toEqual({ done: true, value: 1 });
  expect(await second).toEqual({ done: true, value: 2 });
});
