# Native Bun port: current validation

The narrative is [docs/BUN_PORT.md](../../docs/BUN_PORT.md) (psbun, Bun station 5 port). This file is the console log.

## Bun.serve bring-up (2026-12-06)

Console 192.168.68.118, `elfldr`/`shsrv`/`klogsrv` running, `/data/ps5term-dev/bun.elf` = the 1.4.5 build above (SHA-256 `4f64809d…`). `probes/probe_serve.c` checks what uSockets' `Bun.serve` relies on; `python3 -m tools.dev.ps5_bun_console run build/bun-port/probe_serve.elf`:

```
[probe_serve] check A: F_GETFL=0x6 (O_NONBLOCK set) F_GETFD=0 (FD_CLOEXEC missing)
[probe_serve] check A: FAIL flag not set F_GETFL=0x6 F_GETFD=0
[probe_serve] check A: empty accept is EAGAIN
[probe_serve] check B: ok
[probe_serve] check C: diag batch ret=-1 errno=2 sent=1 readable=0 batch-abort=yes
[probe_serve] check D: setsockopt SO_ACCEPTFILTER dataready ret=-1 errno=2
[probe_serve] check D: ok
[probe_serve] check E: ok
FAIL probe_serve 22
```

- A: `socket(SOCK_NONBLOCK|SOCK_CLOEXEC)` honours `SOCK_NONBLOCK` (FreeBSD `O_NONBLOCK` is `0x4`) and ignores `SOCK_CLOEXEC`. An empty non-blocking `accept` is `EAGAIN`, so uSockets' accept loop cannot block.
- B: `EVFILT_USER` add, `NOTE_TRIGGER` from another thread and `EV_CLEAR` all work, so uSockets' async wakeup (thread pool, HTTP client thread, signals, DNS) is sound.
- C (diagnostic): a change batch whose first entry fails (`EV_DELETE` of an absent filter, `ENOENT`) with no event list aborts the rest; the following `EV_ADD` is not applied. This is FreeBSD semantics.
- D: there is no `dataready` accept filter (`ENOENT`). uSockets ignores the failure and accepts without it.
- E: loopback connect, `accept4(SOCK_NONBLOCK|SOCK_CLOEXEC)`, ping/pong all pass.

`serve/console/smoke.js` on the unmodified binary (`launch /data/ps5term-dev/bun.elf /data/ps5term-dev/serve/console/smoke.js`): `plain 200 ok`, `file 200 791`, `stopped`, `exit=0`. `Bun.serve`, a `Bun.file` read through the thread pool and in-process `fetch` through the HTTP client thread all work. The 2026-11-21 report was the `bun serve` CLI subcommand (a package script passthrough), not `Bun.serve`.

No fix applied. The only failed check is the missing `FD_CLOEXEC`. A spawned child gets only fds 0–2 (`ps5compat/spawn.c`), so the flag has no observable effect, and `CLAUDE.md` §3 allows native changes only when they are proven necessary. The plan's `__wrap_socket` row stays unapplied unless a contract test depends on it.

Contract suite, first psbun run (`serve/contract`, 43 tests): 40 passed. The three failures and their causes:

- `process.memoryUsage.rss()` throws `ENOMEM` on the console. `getRSS` reads `sysctl({KERN_PROC_PID})` into the SDK's `struct kinfo_proc`; [INFERENCE] Sony's struct is larger. psbun-serve now reports `rssBytes: null` there, and the soak reads RSS from shsrv `ps`. No native change: the RSS memory limit is unavailable on psbun.
- Backpressure: the PS5 pulled only 256 KiB while the client paused (backpressure works). The small send buffer stalled the write, and Bun's 4 s `idleTimeout` then closed the socket mid-body. The test now runs on its own instance with a 30 s idle timeout.
- Keep-alive requests closed without a response (8 of 1,800 under 8-way load). Probe check F (`EV_RECEIPT`, one receipt slot per change) passes: `ret=2`, `[0] EV_ERROR data=2`, `[1] EV_ERROR data=0`, and the `EV_ADD` after the failed delete is applied. So a FreeBSD `kevent64` shim fix in uSockets is possible. Built and tested, it did not change the count. The count drops to 0 with `idleTimeout=30`, and ref shows the same rate over long runs (7,184 of 1.43 M requests in its 30 min soak). The cause is upstream: uSockets' timer ticks every 4 s, and a keep-alive socket idle at the tick can be closed between two requests. The `EV_RECEIPT` patch was reverted (branch `ps5-1.4.5` back at `72a4658b`, console `bun.elf` back to SHA-256 `4f64809d…`). In `kqueue_change` the write delete that can hit `ENOENT` is the last change, so the batch abort drops nothing after it.
- `DrainTimeout`: the server logged `drain timeout` 2000 ms after `shutdown begin`. The 15 s the test saw was harness latency (shell `kill`, plus `launch`'s exit reporting). The test now measures the server's own log timestamps.

shsrv's `procstat -f` prints nothing and `sysctl` is not available through it, so psbun-serve counts descriptors in-process: an `fstat` scan of 0..`PSBUN_MAX_FDS`+64 takes about 3 ms on the console.

Second psbun run (after these fixes, stopped by the user before `ShortLeak`): the 33 tests it reached passed, including Backpressure, DrainTimeout, Bodies, GracefulShutdown, Errors, Ops and Reload. Cancellation, Sighup, Supervisor, Timeouts, Tls and WebSocket had passed in the first run. `compare.py` reports `same` for every test except the known client-timing case in `serve/contract/known-differences.json`. The SSH drop test (`serve/contract/test_ssh.py`) and the psbun soak were not run.

Reference soak (host, Bun 1.4.5, `soak/soak.py --target ref --duration 1800`): 1,434,950 requests, 0 unexpected statuses, 0 refused, no restart, `/hello` p99 1 ms, fds back to 7 after idle, RSS flat at 51–54 MiB. Only the slope criterion failed (1.86 MiB/h): ±1 MiB GC jitter over 25 min is above a 1 MiB/h threshold. The first hour of the stopped 24 h run stayed at 53–55 MiB and 39 fds over 2.9 M requests.

## Bun 1.4.5 security update (2026-12-06)

Upstream `bun-v1.4.5` = `a7733435cf40429e3b35c36072769df2052b80f1` (tarball SHA-256 `f9815b6fbf8459d39936cf42cfd1f632b0e90eb5cd56af7437cac4b540bb6cf8`). The 23 files the PS5 port changes were not touched upstream between 1.4.4 and 1.4.5; the PS5 commit cherry-picked without conflicts and its diff is identical to the 1.4.4 one. `scripts/build/deps/webkit.ts` is unchanged, so WebKit and ICU were not rebuilt. `.deps/bun-port/bun` branch `ps5-1.4.5` holds the tree (`ps5-1.4.4` keeps the previous one); the 1.4.4 binaries are kept as `build/bun-port/bun-1.4.4.elf` and `bun-profile-1.4.4`.

The build (`ninja -C build/ps5`) exited 0. Stripped `bun.elf`: 120539608 bytes, SHA-256 `4f64809de5913a62af2415e17bcf3e5df8e5017e91123bded82c39feb1b7927d`. `bun-profile` passed `audit_syscalls.py`: 36 syscall sites, zero failures. The export check passed with 818 exported symbols; the upstream FreeBSD checks report the same four differences as the 1.4.4 binary (SDK shared libraries, `__gxx_personality_v0`, `thread_atexit_init`, ELF type / PT_TLS).

Console (192.168.68.118; `elfldr`, `shsrv`, `klogsrv` running before and after), `bun.elf` uploaded to `/data/ps5term-dev/bun.elf` (upload SHA-256 as above), each run through `launch` with exit 0:

| Command | Output |
| --- | --- |
| `--version` | `1.4.5` |
| `-e 'console.log(process.platform, process.arch, 1+1)'` | `freebsd x64 2` |
| `process.versions.llhttp`, `bun:sqlite` `select sqlite_version()` | `9.4.4 3.54.1` |
| `Bun.zstdDecompressSync(Bun.zstdCompressSync('hi'))` | `hi` |
| `` Bun.$`echo hi` `` | `hi` |
| `Bun.spawn` of `bun.elf -e 'console.log(7)'` | `7`, exit 0 |
| `fetch` google.com, example.com | `200 200` |
| `tls.connect` to google.com | `TLSv1.3 true` |
| `dns.lookup('example.com')` | `ok` |
| `--cwd=/data/ps5term-dev/t145 install --cache-dir /data/ps5term-dev/cache --backend=copyfile` (dependency `is-number@^7.0.0`) | `bun install v1.4.5 (a7733435c)`, `+ is-number@7.0.0`, 1 package installed |
| same with `install --force` | `+ is-number@7.0.0`, 1 package installed |
| same with `add semver` | `installed semver@7.8.6 with binaries: semver` |
| `require('/data/ps5term-dev/t145/node_modules/semver').valid('1.2.3')` | `1.2.3` |

`/data/ps5term-dev/t145` was removed afterwards with `fs.rmSync`.

## Console gate stopped (2026-11-20)

The Bun executable linked and stripped successfully (120441032 bytes).
Uploaded SHA-256: `107438dacad38c95d12d328cb5024bf27e932a5a1dad4787fbd197f71a66133c`.
The corresponding unstripped `bun-profile` passed `audit_syscalls.py`: 39 syscall sites, zero failures.
The export check passed with 818 exported symbols. Upstream FreeBSD checks still report differences in SDK shared libraries, exception personality, TLS initialization and payload segment layout; these checks have not been adapted or waived.

The first `--version` execution through the development launcher timed out after 60 seconds without output. The harness recorded launcher PID 382 and child PID 383. At timeout its process snapshot showed launcher PID 382, which it killed; the captured output did not establish the child's exit status. Execution stopped until the user authorized renewed diagnosis.

Captured relevant output:

```text
[launch] PID 382
[launch] listening on 9301
[launch] child PID 383
TIMEOUT launch after 60s
ps: 382         1       89       89        0      SLEEP   0000                3.8 /   16.6  payload.elf
killed own pid 382
--- program output so far ---
```

The uploaded test executable remains at `/data/ps5term-dev/bun.elf`; cleanup was not attempted after the stop. Bun is not console-validated, and addon/integration gates must not proceed.

## Authorized diagnostic rerun

A read-only process snapshot after the first stop showed all three required daemons and no PID 382 or 383. The user then authorized diagnosis. A temporary host-side wrapper captured klog before the harness's `[launch]` filter, without changing the binary, timeout or PID cleanup. The wrapper was restored afterward.

The single rerun recorded launcher PID 415 and Bun child PID 416. The kernel reported:

```text
# signal: 11 (SIGSEGV)
# proc ID: 416
# proc name: /data/ps5term-dev/bun.elf
# reason: page fault (user read data, page not present)
# fault address: 0000000000000028
# r14: 0000000000000000
# rip: 00000002020ff540
# backtrace:
# 000000020244bfe4
# 0000000202445cc7
# 0000000202445a4c
```

The launcher still timed out at 60 seconds with empty stdout; the harness killed its own PID 415. No further console requests were made after this timeout.

Local symbolization with inferred load base `0x200004000` resolves the fault to `_mi_auto_process_init`, `vendor/mimalloc/src/init.c:627`, and the stack to `payload_init`, `__crt_start`, `_start`. This base is supported by matching all stack addresses and the fault instruction: ELF address `0x20fb540` is `cmpq $0, 0x28(%r14)`, consistent with the recorded zero register and fault address. The source dereferences `subproc->theap_meta` after `_mi_theap_subproc(theap)` returns null. Why allocator initialization left that pointer null remains unresolved; this is not evidence of a JIT or terminal failure.

The existing launcher-only log filter hid the fatal-signal report. No runtime fix or passing Bun gate is claimed.

## mimalloc TLS fix (2026-11-20)

Cause: the PS5 target only has emulated TLS, so mimalloc's `__thread` default theap was still the empty sentinel after `mi_process_init` (`theap->heap == NULL`, read at `+0x28`). `scripts/build/deps/mimalloc.ts` now builds mimalloc with `MI_TLS_MODEL_PTHREADS=1` (no `-ftls-model`) for `x86_64-sie-ps5`. Rebuilt binary: `_mi_auto_process_init` no longer touches `__emutls_v.__mi_theap_default`; `audit_syscalls.py`: 39 sites, 0 failures; upload SHA-256 `07317f7b080afa92d83e8b14d9bf9809142d4cdbc198e692f1288db315b949ae`.

Rerun of `--version` (launcher PID 435, child PID 436): startup now passes the allocator and reaches Bun's crash handler, which printed its banner (`Bun v1.4.4 (38afee6c8) FreeBSD x64`, `CPU: sse42 popcnt avx avx2`) and then produced nothing more; timeout at 60 s, launcher 435 killed. No kernel fatal-signal report for 436 was captured. Execution stopped again per the safety gate.

## Runtime fixes after the first start (2026-11-21)

Gate set passing on the console: `--version` → `1.4.4`; `-e 'console.log(process.platform, process.arch, 1+1)'` → `freebsd x64 2`; `Bun.$\`echo hi\`` → `hi`; `Bun.spawn([bun.elf, "-e", "console.log(7)"])` → `7 0`; `fetch("https://google.com/")` and `fetch("https://example.com/")` → 200; `tls.connect` to google.com → TLSv1.3, authorized.

Each fix is limited to the PS5 build (`x86_64-sie-ps5`, `__PROSPERO__`, `libc_unstable_freebsd_version = "11"`) or lives in ps5compat:

| Symptom | Cause | Fix |
| --- | --- | --- |
| Crash in mimalloc on the first allocation of a second thread | `%fs:0` is not a unique per-thread pointer on the PS5 | `vendor/mimalloc/include/mimalloc/prim-tls.h`: `MI_PRIM_THREAD_ID()` is `pthread_self()` under `__PROSPERO__` |
| `Bun.$` fails | The kernel refuses `F_DUPFD_CLOEXEC` with `EOPNOTSUPP` on every descriptor type (`probe_fcntl`) | `__wrap_fcntl` composes `F_DUPFD` + `F_SETFD FD_CLOEXEC` |
| `dns.lookup` fails with `EAI_SERVICE` | The console's `getaddrinfo` refuses a numeric service without a socket type | `__wrap_getaddrinfo` resolves without the service and stores the port |
| `DNS_ECONNREFUSED` | c-ares finds no `/etc/resolv.conf` and asks 127.0.0.1 | `src/dns/lib.rs`: the default backend is `System` (the console's own resolver; its DNS server is not changed) |
| Any failed `openat`, `fstatat`, `unlinkat`, `mkdirat`, `renameat`, … returns a "success"; HTTPS hung in `read(2, …)` | The SDK's `libc.a` (`syscalls.o`) defines 33 calls as `syscall; ret` with no carry check, so the kernel's error number comes back as the result: `openat("/etc/ssl/cert.pem")` returned 2 (ENOENT), Bun read that "descriptor" (stderr, the host socket) and blocked (`probe_openat`) | `ps5compat/syscall_errno.S`: `__wrap_NAME` calls the SDK stub and, on carry (`ret` keeps the flags), sets `errno` and returns -1. No new system call instruction; `syscall`, `ptrace` and `posix_fadvise` (which returns its error by design) are left alone |
| `bun install` fails with `failed to resolve cache dir … EINVAL` | Bun turns descriptors back into paths with FreeBSD 13's `fcntl(F_KINFO)`; the PS5 kernel refuses it (EINVAL) and also lacks FreeBSD 11's `sysctl kern.proc.filedesc` (ENOENT) (`probe_fdpath`) | `ps5compat/fdpath.c` remembers the path given to `open`/`openat`/`dup`/`dup2`/`fcntl(F_DUPFD*)` and forgets it in `close`; `ps5compat_fd_path` returns `realpath` of it only while `stat` and `fstat` agree on device and inode (otherwise ENOENT). `bun_sys::get_fd_path` and `bun_core::fd_path_raw` call it on the PS5 |
| `fs.copyFileSync` fails with `ENOSYS` | The kernel has no `copy_file_range`, and Bun's FreeBSD code falls back to read/write only on EXDEV/EINVAL/EOPNOTSUPP/EBADF | ps5compat's `copy_file_range` is a read/write loop with the system call's offset and return semantics (what FreeBSD's kernel does for file systems without a native copy) |
| `bun install`: `EOPNOTSUPP: failed copying files from cache` | `/data` supports neither hard links nor symbolic links (`link` and `symlink` both fail with EOPNOTSUPP) | `src/install/PackageInstall.rs`: on the PS5 an `EOPNOTSUPP` from `linkat` is treated like `EXDEV`, so Bun switches to copying |
| `bun install --force`: `the downloaded package was not found in the cache` | The kernel answers `faccessat` and `readlinkat` with ENOSYS, `utimensat` with EACCES and `futimens` with ESRCH; `eaccess` is another bare SDK stub and gives ENOSYS (`probe_faccessat`). Payloads run with real uid 1 and effective uid 0 | `ps5compat/fdpath.c` implements them without ever making those calls: `faccessat` `F_OK` with `fstatat`, other modes with `access` on the directory descriptor's path (real ids) or, for `AT_EACCESS` and `eaccess`, the kernel's permission rule with the effective ids; `readlinkat` with `readlink`; `utimensat`/`futimens` with `utimes`/`lutimes`/`futimes` (microsecond precision, `UTIME_NOW`/`UTIME_OMIT` honoured). `/data` (nullfs) ignores access times even for the kernel's own `utimes` |
| `bun add semver`: `failed to link semver: EOPNOTSUPP` | `node_modules/.bin` entries are symbolic links, which `/data` cannot hold | `src/install/bin.rs` (`symlink_or_shim`, `readlink_or_shim`) and `src/install/prune.rs`: on the PS5, an `EOPNOTSUPP` from `symlink` writes a bin shim (`ps5compat/binshim.c`), which Bun reads back as a link. `ps5compat/spawn.c` runs the shim's target in `bun.elf` |
| `readdir` of anything under `/data` fails with `EINVAL` | `/data`'s file system refuses `getdents` buffers smaller than its 64 KiB `st_blksize`; `/` accepts 512 bytes (`probe_getdents`) | `src/sys/lib.rs` and `src/runtime/node/dir_iterator.rs`: 128 KiB heap buffer on the PS5 (8 KiB inline elsewhere) |

`__wrap_mmap` logs every failed `mmap` to klog (`ps5compat: mmap(...) pid N: errno E`). It was added while chasing an intermittent libpas `PAS_ASSERT` (`pas_compact_heap_reservation_try_allocate`) in nested `Bun.spawn`; 13 of 14 runs passed and no failure has been logged since. `probe_mmap` shows 1 GiB reservable and 512 MiB touchable, so it is not a memory budget.

The crash handler prints `PS5 crash:`, `rip`, `rsp` and 600 stack words before its metadata (which hangs after `Args:` when stderr is a socket). The PS5 `mcontext` has six more words than FreeBSD's before `mc_trapno`, so `rip` is ucontext word 28 and `rsp` word 31; `mc_rip`/`mc_rbp` from the FreeBSD layout are wrong there. To see where a hung process waits, send it `kill -s SEGV <pid>` through shsrv and symbolize the stack words with `llvm-addr2line -e bun-profile <address - 0x200004000>`.

Test harness: `ps5_bun_console.run` stores arguments one per line, so it now refuses arguments containing a newline (multi-line `-e` scripts were silently cut after their first line and looked like hangs). The build does not track `libps5compat.a`: after changing only ps5compat sources, delete `build/ps5/bun` and `bun-profile` to force a relink.

Out of scope by the user's decision: the oh-my-pi (`omp`) addon, its global install tree and the `omp` command.

## `bun serve` hang + `install -g` panic mitigation (2026-11-21)

User report: `bun serve` produced no response; after stopping it, `bun install -g omp`
triggered a kernel panic. No capture of that panic exists in the repo or `/tmp` (the only
klog on the host, `/tmp/klog.txt`, predates it), so the cause below is inferred. Evidence:

- `/tmp/klog.txt` (host capture from an earlier session on `/data/ps5term-dev/jsc.elf`) repeatedly shows
  `[KERNEL] WARNING: called fdescfree(), but remain BUDGET_FD_FILE (ret=450–452)` around
  payload exits, plus a fatal `SIGILL` (privileged instruction) in `jsc.elf`. [INFERENCE]
  Leaked file descriptors from a hung `serve` are a plausible precursor to the later panic.
- Docs already record that payloads cannot write `/data/ps5term/bun/bin` (`EACCES`), that
  `/data` has no hard links/symlinks, and that tab stdio is one TCP socket (crash metadata
  hangs after `Args:`).
- `probe_event` proves kqueue+eventfd+timer; uSockets FreeBSD wakeup uses `EVFILT_USER`,
  which has **not** been probed. `Bun.serve` was never a console gate.

Highest-layer mitigations (no Bun rebuild):

- Shell: inject `--backend=copyfile` after `install`/`add`/`update` unless the user
  already chose a backend. `bun serve` is passed through (a package.json script named `serve` is legitimate).
- `ps5term-run.c` and `launch.c`: `BUN_INSTALL_BIN=…/user-bin`,
  `BUN_INSTALL_GLOBAL_DIR=…/install/global`, `BUN_CONFIG_MAX_HTTP_REQUESTS=4`,
  `UV_THREADPOOL_SIZE=2`, and `BUN_JSC_useJIT=0` on the dev launcher (it was missing).
- `ensure_bun_installed` creates `user-bin` and `install/global` under the Bun tree.

Console follow-up for the user: reboot if still wedged; before another heavy install, `ps`
and `kill` leftover `bun.elf`; avoid long-running `Bun.serve` / large `install -g` until revalidated.

## Link and compatibility changes

The Sony clang driver forces unified full LTO, incompatible with the Rust ThinLTO inputs. The link uses the FreeBSD ELF driver with explicit SDK startup objects, SDK linker script, PIE and 16 KiB page alignment. Compilation remains targeted to the PS5 SDK. The generic Bun ELF export script avoids the FreeBSD CRT-only `environ` and `__progname` exports.

Socket-backed terminals have no device pathname (`ttyname_r` reports `ENOTTY`, or the descriptor error); PTY creation reports `ENOSYS`. `initgroups` reads `/etc/group` before calling the SDK `setgroups`; a missing/unreadable database fails without changing groups. This API has compiled but has not been exercised on the console.

SDK syscall constants 27 (`recvmsg`), 28 (`sendmsg`), 93 (`select`) and 97 (`socket`) were added to the audit allowlist after checking `target/include/sys/syscall.h` and references in SDK libc routines.

Source patches and the reproducible Bun build stage remain unfinished; current Bun changes are in `.deps/bun-port/bun` and the build environment is in `build/bun-port/bunenv.sh`.
