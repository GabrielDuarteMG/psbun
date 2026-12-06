// psbun-serve CLI: run [--supervise] <app.js> | start --detach <app.js> | status | stop.
// GPL-3.0-or-later.
import { resolve } from "node:path";
import { pathToFileURL } from "node:url";
import { ConfigError, loadConfig } from "./config.js";
import { start, status, stop } from "./detach.js";
import { createLogger } from "./log.js";
import { serve, servedHandle } from "./index.js";
import { runSupervised } from "./supervisor.js";

const cliPath = import.meta.path;
const USAGE = "usage: cli.js run [--supervise] <app.js> | start --detach <app.js> | status | stop";

async function main(argv) {
  const [command, ...rest] = argv;
  const flags = rest.filter((a) => a.startsWith("--"));
  const app = rest.find((a) => !a.startsWith("--"));
  const config = loadConfig();
  if (command === "run" && app) {
    if (flags.includes("--supervise")) {
      const log = createLogger({ level: config.logLevel }).child({ role: "supervisor" });
      return runSupervised({ bunPath: config.bunPath, args: [cliPath, "run", resolve(app)], log, drainTimeoutMs: config.drainTimeoutMs });
    }
    const mod = await import(pathToFileURL(resolve(app)).href);
    const def = mod.default;
    if (def && typeof def === "object" && (def.fetch || def.routes)) serve(def);
    else if (!servedHandle()) {
      console.error(`${app}: neither exports a server config (default with fetch/routes) nor calls serve()`);
      return 2;
    }
    return null; // keep serving
  }
  if (command === "start" && flags.includes("--detach") && app) return start({ app: resolve(app), config, cliPath });
  if (command === "status") return status({ config });
  if (command === "stop") return stop({ config });
  console.error(USAGE);
  return 2;
}

try {
  const code = await main(process.argv.slice(2));
  if (code !== null && code !== undefined) process.exit(code);
} catch (err) {
  if (err instanceof ConfigError) {
    console.error(err.message);
    process.exit(2);
  }
  throw err;
}
