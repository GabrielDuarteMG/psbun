// psbun-serve contract fixture: the server under test, identical on reference Bun and psbun.
// Configured only through PSBUN_* env (see harness.py). GPL-3.0-or-later.
import { createWorkerPool, serve } from "../src/index.js";

const stats = {
  cancelled: 0,
  bigPulledBytes: 0,
  wsBackpressured: 0,
  wsDropped: 0,
  wsDrains: 0,
  lastClose: null,
};
let pool = null;
const KB = new Uint8Array(1024).fill(120);
const CHUNK16 = new Uint8Array(16 * 1024).fill(97);
const CHUNK64 = new Uint8Array(64 * 1024).fill(98);
const int = (v, d) => (v === null || v === "" || Number.isNaN(Number(v)) ? d : Number(v));

function headersApi() {
  const h = new Headers();
  h.append("X-Multi", "a");
  h.append("x-multi", "b");
  h.append("Set-Cookie", "a=1");
  h.append("Set-Cookie", "b=2");
  h.set("X-Single", "one");
  const before = h.has("x-single");
  h.delete("X-Single");
  return {
    multi: h.get("x-multi"),
    hadSingle: before,
    hasSingle: h.has("x-single"),
    setCookie: h.getSetCookie(),
    missing: h.get("nope"),
    entries: [...h.entries()],
  };
}

function makeOptions(helloText) {
  return {
    routes: {
      "/r/static": new Response("static"),
      "/r/users/:id": (req) => Response.json({ id: req.params.id }),
    },
    async fetch(req, server) {
      const url = new URL(req.url);
      const q = url.searchParams;
      switch (url.pathname) {
        case "/hello":
          return new Response(helloText);
        case "/echo":
          return new Response(await req.arrayBuffer(), {
            headers: { "content-type": req.headers.get("content-type") ?? "application/octet-stream" },
          });
        case "/count": {
          let bytes = 0;
          for await (const chunk of req.body ?? []) bytes += chunk.byteLength;
          return Response.json({ bytes });
        }
        case "/req":
          return Response.json({ method: req.method, url: req.url, pathname: url.pathname, search: url.search });
        case "/form": {
          const out = {};
          for (const [k, v] of await req.formData())
            out[k] = typeof v === "string" ? v : { name: v.name, size: v.size, type: v.type };
          return Response.json(out);
        }
        case "/json":
          return Response.json({ a: 1 });
        case "/redirect":
          return Response.redirect("/hello", 302);
        case "/empty":
          return new Response(null, { status: 204 });
        case "/status":
          return new Response(q.get("text") ?? "", { status: int(q.get("code"), 200), statusText: q.get("text") ?? "" });
        case "/cookies": {
          const headers = new Headers();
          headers.append("Set-Cookie", "a=1; Path=/");
          headers.append("Set-Cookie", "b=2; Path=/; HttpOnly");
          return new Response("cookies", { headers });
        }
        case "/echo-headers":
          return Response.json(Object.fromEntries(req.headers));
        case "/headers-api":
          return Response.json(headersApi());
        case "/slow":
          await Bun.sleep(int(q.get("ms"), 1000));
          return new Response("done");
        case "/stream": {
          let left = int(q.get("kb"), 64) * 1024;
          return new Response(
            new ReadableStream({
              pull(controller) {
                if (left <= 0) return controller.close();
                const chunk = left >= CHUNK16.length ? CHUNK16 : CHUNK16.subarray(0, left);
                left -= chunk.length;
                controller.enqueue(chunk);
              },
            }),
          );
        }
        case "/stream-forever":
          return new Response(
            new ReadableStream({
              async pull(controller) {
                await Bun.sleep(50);
                controller.enqueue(KB);
              },
              cancel() {
                stats.cancelled++;
              },
            }),
          );
        case "/big": {
          let left = int(q.get("mb"), 32) * 1048576;
          return new Response(
            new ReadableStream({
              pull(controller) {
                if (left <= 0) return controller.close();
                left -= CHUNK64.length;
                stats.bigPulledBytes += CHUNK64.length;
                controller.enqueue(CHUNK64);
              },
            }),
          );
        }
        case "/throw":
          throw new Error("boom");
        case "/throw-async":
          await Bun.sleep(1);
          throw new Error("boom-async");
        case "/ip":
          return Response.json(server.requestIP(req));
        case "/req-timeout":
          server.timeout(req, 1);
          await Bun.sleep(10000);
          return new Response("late");
        case "/offload":
          pool ??= createWorkerPool({ url: new URL("./worker.js", import.meta.url).href, size: 1, timeoutMs: 10000 });
          return Response.json(await pool.run({ ms: int(q.get("ms"), 100) }));
        case "/stats":
          return Response.json(stats);
        case "/reload":
          handle.reload(makeOptions("reloaded"));
          return new Response("ok");
        case "/__crash":
          if (process.env.PSBUN_CONTRACT_CRASH === "1") process.kill(process.pid, "SIGKILL");
          return new Response("Not Found", { status: 404 });
        case "/ws":
          if (server.upgrade(req)) return undefined;
          return new Response("upgrade failed", { status: 400 });
        default:
          return new Response("Not Found", { status: 404 });
      }
    },
    websocket: {
      open(ws) {
        ws.subscribe("room");
      },
      message(ws, message) {
        if (typeof message === "string" && message.startsWith("pub:")) {
          ws.publish("room", message.slice(4));
        } else if (typeof message === "string" && message.startsWith("flood:")) {
          const n = int(message.slice(6), 1);
          for (let i = 0; i < n; i++) {
            const r = ws.send(CHUNK64);
            if (r === -1) stats.wsBackpressured++;
            else if (r === 0) stats.wsDropped++;
          }
        } else {
          ws.send(message);
        }
      },
      drain() {
        stats.wsDrains++;
      },
      close(ws, code, reason) {
        stats.lastClose = { code, reason };
      },
    },
  };
}

const handle = serve(makeOptions("hello"));
