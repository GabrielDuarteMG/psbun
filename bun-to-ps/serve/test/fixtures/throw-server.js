// Child process for runtime.test.js: bun test reports handler errors as test failures, so the
// throwing-handler case runs in its own process. Prints the server URL, then serves.
import { loadConfig } from "../../src/config.js";
import { createLogger } from "../../src/log.js";
import { createServer } from "../../src/runtime.js";

const log = createLogger({ level: "debug", write: (s) => process.stderr.write(s) });
const h = createServer({
  port: 0,
  hostname: "127.0.0.1",
  development: false,
  fetch(req) {
    const { pathname } = new URL(req.url);
    if (pathname === "/throw") throw new Error("boom");
    if (pathname === "/throw-async") return Promise.reject(new Error("boom"));
    return new Response("alive");
  },
}, loadConfig({}), log);
console.log(h.server.url.href);
