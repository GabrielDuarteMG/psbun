# ADR 0001: Bun.serve boundary on psbun

Status: accepted (2026-12-06)

## Context

psbun is upstream Bun 1.4.5 compiled for the PS5 payload environment. Upstream `Bun.serve` is Rust
(`src/runtime/server/*.rs`) on top of uSockets (C), exposed to JavaScript through Bun's own JSC
bindings. The PS5 differs from FreeBSD in socket, kqueue and process details, which ps5compat
closes. A long-lived server also needs drain, health, limits, logs and restart, which upstream
leaves to the application.

## Decision

- The Rust/JS boundary is Bun's in-binary JSC bindings for `Bun.serve`. No new HTTP server, no
  Node-API addon (dynamic `.node` loading is blocked on the PS5, F21), no `bun:ffi` shim (unvalidated, F22).
- PS5 I/O gaps are closed in ps5compat as C `--wrap` wrappers (`tooling/bun-port/ps5compat`), because
  they must also apply to the C probes that link `libps5compat.a`. Pure policy stays in `ps5compat-rs`.
  A Bun or uSockets patch is a last resort, kept as a file under `tooling/bun-port/patches/`.
- Operations (drain, health, limits, timeouts, structured logs, supervisor, detach) are plain ESM
  JavaScript in `bun-to-ps/serve/`, so the same code runs on reference Bun and psbun.
- Upstream builds with `panic = "abort"` and `bun_crash_handler` aborts, so `catch_unwind` is
  unreachable. Rust panic containment is process-level: the psbun-serve supervisor restarts the
  server (first restart after 250 ms, at most 10 per rolling 60 s), systemd uses `Restart=on-failure`.
  `ps5compat-rs` denies `unwrap`, `expect`, `panic` and undocumented `unsafe` outside tests.
- JavaScript exceptions in `fetch` or `error` map to 500 through upstream `RequestContext`, and the
  process stays alive; psbun-serve logs and rethrows them and never replaces that path.

## Consequences

- Behaviour matches upstream Bun wherever the contract suite passes on both targets; differences are
  listed in `serve/contract/known-differences.json` and the compatibility matrix.
- "Rust panic returns 500" is partial: a panic aborts the process, the client sees a reset, and the
  supervisor brings the server back.
- A foreground server on the PS5 dies when its SSH session drops (the launcher SIGKILLs it); long-lived
  servers use `start --detach`.
