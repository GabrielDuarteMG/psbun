// psbun-serve: upstream Bun.serve with the operations layer. GPL-3.0-or-later.
import { loadConfig } from "./config.js";
import { createLogger } from "./log.js";
import { createServer } from "./runtime.js";
import { installSignalHandlers } from "./signals.js";

export { ConfigError, loadConfig } from "./config.js";
export { createLogger } from "./log.js";
export { createWorkerPool } from "./offload.js";
export { createServer } from "./runtime.js";

let served = null;

// The handle of the server started by serve() in this process, if any (cli.js uses it).
export const servedHandle = () => served;

export function serve(options, { env = process.env } = {}) {
  const config = loadConfig(env);
  const log = createLogger({ level: config.logLevel });
  const handle = createServer(options, config, log);
  installSignalHandlers(handle, config, log);
  log.info("listening", { url: handle.server.url.href });
  served = handle;
  return handle;
}
