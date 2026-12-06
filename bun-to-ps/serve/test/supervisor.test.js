import { expect, test } from "bun:test";
import { mkdtempSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { createLogger } from "../src/log.js";
import { nextRestart, runSupervised } from "../src/supervisor.js";

test("backoff grows 250, 500, 1000, 2000 then stays at 2000", () => {
  const history = [];
  const delays = [];
  for (let i = 0; i < 6; i++) {
    history.push(i * 100);
    delays.push(nextRestart(history, i * 100).delayMs);
  }
  expect(delays).toEqual([250, 500, 1000, 2000, 2000, 2000]);
});

test("failures older than 60 s no longer count", () => {
  expect(nextRestart([0, 1000, 2000, 70000], 70000).delayMs).toBe(250);
});

test("more than 10 restarts within 60 s hits the limit", () => {
  const ten = Array.from({ length: 10 }, (_, i) => i * 1000);
  expect(nextRestart(ten, 10000).limit).toBe(false);
  expect(nextRestart([...ten, 11000], 11000).limit).toBe(true);
  expect(nextRestart([...ten, 61000], 61000).limit).toBe(false);
});

test("runSupervised restarts a crashing child and passes PSBUN_RESTARTS", async () => {
  const dir = mkdtempSync(join(tmpdir(), "psbun-sup-"));
  const script = join(dir, "child.js");
  const marker = join(dir, "runs");
  writeFileSync(script, `
    import { appendFileSync } from "node:fs";
    appendFileSync(${JSON.stringify(marker)}, process.env.PSBUN_RESTARTS + "\\n");
    process.exit(Number(process.env.PSBUN_RESTARTS) < 2 ? 3 : 0);
  `);
  const lines = [];
  const log = createLogger({ level: "debug", write: (s) => lines.push(s) });
  const code = await runSupervised({ bunPath: process.execPath, args: [script], env: process.env, log, drainTimeoutMs: 1000, exit: (c) => c });
  expect(code).toBe(0);
  expect(await Bun.file(marker).text()).toBe("0\n1\n2\n");
  expect(lines.filter((l) => l.includes('"msg":"child exited"'))).toHaveLength(2);
});
