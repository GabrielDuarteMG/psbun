// psbun Bun.serve console smoke: plain response, Bun.file through the thread pool, in-process
// fetch through the HTTP client thread, then a clean stop. GPL-3.0-or-later.
setTimeout(() => {
  console.log("TIMEOUT");
  process.exit(2);
}, 20000).unref();

const server = Bun.serve({
  hostname: "127.0.0.1",
  port: 0,
  async fetch(req) {
    const { pathname } = new URL(req.url);
    if (pathname === "/file") return new Response(String((await Bun.file(import.meta.path).text()).length));
    return new Response("ok");
  },
});

const plain = await fetch(server.url);
console.log(`plain ${plain.status} ${await plain.text()}`);
const file = await fetch(new URL("/file", server.url));
console.log(`file ${file.status} ${await file.text()}`);
await server.stop();
console.log("stopped");
