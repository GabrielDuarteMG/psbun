# psbun-serve

Upstream `Bun.serve` with the parts a long-lived server needs: graceful drain, health, limits,
request timeouts, structured logs, a restart supervisor and detached start. It runs the same way on
reference Bun (Linux) and on psbun (PS5). Boundary decisions: [ADR 0001](../docs/adr/0001-bun-serve-boundary.md).

## Quick start

```js
// index.js
import { serve } from "./src/index.js";
serve({ fetch: () => new Response("hello from psbun\n") });
```

```sh
PSBUN_PORT=8787 bun index.js            # foreground
bun src/cli.js run app.js               # app default-exports {fetch|routes} or calls serve()
bun src/cli.js run --supervise app.js   # restart on crash
```

`serve(options)` takes the normal `Bun.serve` options. Missing `port`, `hostname`, `idleTimeout`,
`maxRequestBodySize` and `tls` come from the environment below; values in `options` win. `fetch` and
every function in `routes` (including `{GET: fn}` objects) run inside the wrapper. Static `Response`
route values bypass it: no request id, no limits, no request log.

## Configuration

| Var | Default | Rule |
| --- | --- | --- |
| `PSBUN_PORT` | Bun's `BUN_PORT`/`PORT`/`NODE_PORT`/3000 | int 0–65535 |
| `PSBUN_HOSTNAME` | Bun default | non-empty |
| `PSBUN_IDLE_TIMEOUT_S` | 10 | int 0–255 |
| `PSBUN_MAX_BODY_BYTES` | 16777216 | int ≥1 |
| `PSBUN_REQUEST_TIMEOUT_MS` | 30000 | int ≥0, 0 = off |
| `PSBUN_DRAIN_TIMEOUT_MS` | 25000 | int ≥0 |
| `PSBUN_MAX_INFLIGHT` | 128 | int ≥1 |
| `PSBUN_MAX_RSS_MB` | 384 | int ≥16 |
| `PSBUN_MAX_FDS` | 1024 | int ≥16 |
| `PSBUN_HEALTH_PATH` | `/healthz` | `""` disables, else starts with `/` |
| `PSBUN_LOG_LEVEL` | `info` | `debug\|info\|warn\|error` |
| `PSBUN_IGNORE_SIGHUP` | `0` | `0\|1` |
| `PSBUN_STATE_DIR` | `<cwd>/.psbun` | non-empty |
| `PSBUN_BUN_PATH` | the running bun | non-empty |
| `PSBUN_START_TIMEOUT_MS` | 30000 | int ≥1000 |
| `PSBUN_MONITOR_INTERVAL_MS` | 1000 | int ≥100 |
| `PSBUN_WORKERS` | 1 | int 1–8 |
| `PSBUN_TLS_CERT_FILE` / `PSBUN_TLS_KEY_FILE` | unset | both or neither, paths only |

An invalid value stops startup with `<VAR>: expected <rule>, got "<value>"` and exit code 2.
[`deploy/serve.env.example`](deploy/serve.env.example) lists them with comments. No secrets go in
config or the repository.

## Running on the PS5

The console has no systemd, tmux or PTY. Closing an SSH session or tab SIGKILLs the program it
started (`ps5term/tooling/run-payload/ps5term-run.c`), so a foreground server never survives a drop.
Use detach; the server then runs supervised with stdout/stderr in `PSBUN_STATE_DIR/serve.log`
(the previous log is kept as `serve.log.1`):

```sh
# in the ps5term shell (SSH port 2222); serve.env sets PSBUN_PORT, PSBUN_STATE_DIR, PSBUN_BUN_PATH
bun --env-file=/data/ps5term-dev/serve/serve.env /data/ps5term-dev/serve/src/cli.js start --detach app.js
bun --env-file=… /data/ps5term-dev/serve/src/cli.js status   # health JSON, exit 0 when healthy
bun --env-file=… /data/ps5term-dev/serve/src/cli.js stop     # SIGTERM, drain, SIGKILL after drain + 10 s
```

Environment reaches the console program only through `--env-file`: the launcher sets a fixed
environment. `start --detach` needs a non-zero `PSBUN_PORT` and a health path.

## Running on Linux

- systemd user unit: copy [`deploy/psbun-serve.service`](deploy/psbun-serve.service) to
  `~/.config/systemd/user/`, write `~/.config/psbun/serve.env` (`PSBUN_BUN`, `PSBUN_SERVE_DIR`,
  `PSBUN_APP` plus `PSBUN_*`), then `systemctl --user enable --now psbun-serve` and
  `loginctl enable-linger $USER` so it outlives SSH logout. systemd restarts it; no `--supervise`.
- tmux: `deploy/tmux-serve.sh start|status|stop|attach` (session `psbun-serve`, supervised).
- `bun src/cli.js start --detach app.js`: own session (setsid), SIGHUP ignored, logs in `PSBUN_STATE_DIR`.

## Limits

| Condition | Response |
| --- | --- |
| draining | 503 `{"error":"draining"}`, `connection: close`, `retry-after: 1` |
| `pendingRequests > PSBUN_MAX_INFLIGHT` or fds > `PSBUN_MAX_FDS` | 503 `{"error":"overloaded"}`, `retry-after: 1` |
| handler slower than `PSBUN_REQUEST_TIMEOUT_MS` | 504 `{"error":"request_timeout","requestId"}` |
| `Content-Length` over `PSBUN_MAX_BODY_BYTES` | 413 from Bun before JS runs |
| RSS over `PSBUN_MAX_RSS_MB` for 3 samples (not on psbun) | drain, exit 75 |
| handler throws | logged, rethrown: the `error` option or Bun's default 500 answers |

Signals: SIGINT/SIGTERM (and SIGHUP unless `PSBUN_IGNORE_SIGHUP=1`) drain for up to
`PSBUN_DRAIN_TIMEOUT_MS`, then force-close and exit 0. A second signal force-closes and exits 1.
An uncaught exception or unhandled rejection drains and exits 70. The supervisor forwards signals,
restarts a failed child after 250/500/1000/2000 ms and gives up (exit 1) after 10 restarts in 60 s.

## Health and logs

`GET|HEAD /healthz` → `{"status":"ok"|"draining","pid","uptimeS","inflight","websockets","rssBytes",
"loopLagMs","fds","aborted","timeouts","rejected","restarts","version","platform"}`. `fds` comes
from `/proc/self/fd` on Linux and from an `fstat` scan elsewhere. On psbun `rssBytes` is `null`
(`process.memoryUsage` fails there), so the memory limit cannot trigger on the PS5. Logs are one JSON object per line (`ts`, `level`, `msg`, `pid`, fields). Request records
carry `id`, `method`, `path`, `status`, `durMs`; headers, bodies and query strings are never logged.
`x-request-id` is echoed when it is 1–128 chars of `[A-Za-z0-9._-]`, else a UUID is generated.

## Contract and soak tests

```sh
bun test test                                                    # unit tests
CONTRACT_TARGET=ref python3 -m unittest discover -s contract -p 'test_contract.py' -v
PS5_HOST=<console> CONTRACT_TARGET=psbun python3 -m unittest discover -s contract -p 'test_contract.py' -v
python3 contract/compare.py ../build/serve-contract/ref.json ../build/serve-contract/psbun.json
SSH_TEST_TARGET=ps5 PS5_HOST=<console> python3 -m unittest contract/test_ssh.py -v
python3 soak/soak.py --target ref|psbun --duration 1800
```

The ref target uses `../build/bun-ref/bin/bun` (Bun 1.4.5) when present, else `BUN_REF` or `bun`.
Soak criteria: RSS at end ≤ baseline × 1.10 + 16 MiB and slope ≤ 1 MiB/h after warm-up; fds ≤
baseline + 16 under load and ≤ baseline + 4 after 30 s idle; unexpected statuses ≤ 0.01%; no
refused connections; no restart; `/hello` p99 ≤ 250 ms (ref) or 1500 ms (psbun).

## Compatibility matrix

Status: `implemented` = contract test passes on reference Bun and psbun; `partial` = a subset
passes, or the feature is untested here (reason given); `unsupported` = does not work (reason).
Evidence: `build/serve-contract/{ref,psbun}.json`, `compare.py` and the [console log](../tooling/bun-port/README.md#bunserve-bring-up-2026-12-06) (2026-12-06, ref Bun 1.4.5 vs psbun 1.4.5).

| Feature | Status | Tests | Notes |
| --- | --- | --- | --- |
| port | implemented | all classes | Fixed port via `PSBUN_PORT`; console 8787. |
| hostname | implemented | all classes | Default all interfaces: the console is reached from the LAN. |
| unix | partial | — | Upstream option, not tested here. |
| reusePort | partial | — | Upstream option, not tested here; `PSBUN_WORKERS` does not start listeners. |
| ipv6Only | partial | — | Upstream option, not tested here. |
| idleTimeout | implemented | Timeouts.test_idle_keepalive_closed, test_silent_connection_closed | uSockets ticks every 4 s: a keep-alive socket idle at the tick can close between two requests (both runtimes; ~0.5% of keep-alive requests under load with 4 s). A stalled write also counts as idle. Before the first request Bun's own 13 s header timeout applies. |
| maxRequestBodySize | implemented | Bodies.* | Content-Length over the limit gets 413 before JS; chunked over the limit closes (known difference: client timing). |
| development | implemented | ErrorsDev.test_throw_dev_html | HTML error page with `NODE_ENV=development`. |
| error | partial | test/runtime.test.js | User `error` handler verified on ref only (unit test). |
| fetch | implemented | HttpBasics.* |  |
| routes | implemented | HttpBasics.test_routes_* | Static `Response` routes bypass the wrapper. |
| tls | implemented | Tls.test_https_hello | Cert/key by path. |
| http2/http3 flags | partial | — | Not tested here. |
| websocket open/message/close/drain | implemented | WebSocketCase.* |  |
| websocket publish/subscribe | implemented | WebSocketCase.test_publish_subscribe |  |
| websocket backpressure | implemented | WebSocketCase.test_backpressure_and_drain | `send` returns -1, `drain` fires, nothing dropped. |
| websocket perMessageDeflate, idleTimeout, sendPings | partial | — | Not tested here. |
| Request | implemented | HttpBasics.test_req_query, test_form_multipart | Custom `statusText` does not reach the wire (Bun writes its own reason phrase). |
| Response | implemented | HttpBasics.* |  |
| Headers | implemented | Headers.* | Iteration order is Bun's: other names first, then each `set-cookie`. |
| request body streaming | implemented | Bodies.test_chunked_upload_counted |  |
| response streaming and backpressure | implemented | Bodies.test_stream_response, Backpressure.* | psbun pulled 256 KiB while the reader paused 3 s. |
| cancellation (`request.signal`) | implemented | Cancellation.* | Stream `cancel()` and `signal` abort on disconnect. |
| `server.stop` drain | implemented | GracefulShutdown.*, DrainTimeout.*, Sighup.* | 10/10 in-flight requests finish after SIGTERM; force-close after the drain timeout. |
| `server.reload` | implemented | Reload.* |  |
| `requestIP` | implemented | HttpBasics.test_ip |  |
| `timeout` | implemented | ServerTimeout.* | 4 s timer granularity. |
| `upgrade` | implemented | WebSocketCase.* |  |
| `pendingRequests`/`pendingWebSockets` | implemented | OpsOverload.test_max_inflight_503, Ops.test_healthz | `pendingRequests` includes the current request. |
| Rust panic → 500 | partial | Supervisor.test_crash_restarts_within_2s | Upstream `panic = "abort"`: the client sees a reset and the supervisor restarts the server within 2 s ([ADR 0001](../docs/adr/0001-bun-serve-boundary.md)). |
| JS exception → 500 | implemented | Errors.test_throw_returns_500_and_process_lives | Same pid before and after. |
| offload Workers | implemented | Ops.test_offload_keeps_loop_free | `/hello` answers while a Worker busy-loops 1 s. |
| memory limit (`PSBUN_MAX_RSS_MB`) | unsupported on psbun | test/runtime.test.js | `process.memoryUsage` fails with ENOMEM on the console (`sysctl KERN_PROC_PID` into the SDK `kinfo_proc`); `rssBytes` is `null`. |
| fd leak check | partial | ShortLeak.test_fds_return_to_baseline | Passes on ref. On psbun the final run was stopped before this test; a manual run of the same load returned 10 → 12 fds after 15 s idle (limit +4). |
| detach survives SSH drop | partial | contract/test_ssh.py | Written; not yet run on the PS5 or Linux (no sshd on the test host). |
