// psbun-serve detach: start a supervised server in the background with logs in stateDir,
// and status/stop it through the pid file. GPL-3.0-or-later.
import { closeSync, existsSync, mkdirSync, openSync, readFileSync, renameSync, rmSync, writeFileSync } from "node:fs";
import { join } from "node:path";

const alive = (pid) => {
  try {
    process.kill(pid, 0);
    return true;
  } catch (err) {
    return err.code === "EPERM";
  }
};

const paths = (config) => ({ pid: join(config.stateDir, "serve.pid"), log: join(config.stateDir, "serve.log") });
const readPid = (file) => {
  try {
    const pid = Number(readFileSync(file, "utf8").trim());
    return Number.isInteger(pid) && pid > 0 ? pid : null;
  } catch {
    return null;
  }
};
const healthUrl = (config) => `http://127.0.0.1:${config.port}${config.healthPath}`;

async function getHealth(config) {
  try {
    const res = await fetch(healthUrl(config), { signal: AbortSignal.timeout(2000) });
    return { status: res.status, body: await res.text() };
  } catch {
    return null;
  }
}

const tail = (file, n) => {
  try {
    return readFileSync(file, "utf8").trimEnd().split("\n").slice(-n).join("\n");
  } catch {
    return "";
  }
};

export async function start({ app, config, cliPath, out = console.log }) {
  if (config.port === undefined || config.port === 0 || !config.healthPath) {
    out("start --detach needs PSBUN_PORT (non-zero) and PSBUN_HEALTH_PATH");
    return 2;
  }
  const p = paths(config);
  mkdirSync(config.stateDir, { recursive: true });
  const running = readPid(p.pid);
  if (running && alive(running)) {
    out(`already running pid ${running}`);
    return 1;
  }
  if (existsSync(p.log)) renameSync(p.log, `${p.log}.1`);
  const fd = openSync(p.log, "a");
  let child;
  try {
    child = Bun.spawn([config.bunPath, cliPath, "run", "--supervise", app], {
      stdin: "ignore",
      stdout: fd,
      stderr: fd,
      detached: true, // setsid on Linux; a no-op on the PS5 (bun-spawn.cpp)
      env: { ...process.env, PSBUN_IGNORE_SIGHUP: "1" },
    });
  } finally {
    closeSync(fd);
  }
  child.unref();
  writeFileSync(p.pid, `${child.pid}\n`);
  const deadline = Date.now() + config.startTimeoutMs;
  while (Date.now() < deadline) {
    const health = await getHealth(config);
    if (health?.status === 200) {
      out(`started pid=${child.pid} url=http://127.0.0.1:${config.port}/ log=${p.log}`);
      return 0;
    }
    if (child.exitCode !== null || child.signalCode !== null) break;
    await Bun.sleep(200);
  }
  out(`start failed; last log lines:\n${tail(p.log, 20)}`);
  try {
    process.kill(child.pid, "SIGTERM");
  } catch {}
  rmSync(p.pid, { force: true });
  return 1;
}

export async function status({ config, out = console.log }) {
  const pid = readPid(paths(config).pid);
  if (!pid || !alive(pid)) {
    out("not running");
    return 1;
  }
  const health = config.healthPath && config.port ? await getHealth(config) : null;
  out(health ? health.body : `pid ${pid} alive, health unavailable`);
  return health?.status === 200 ? 0 : 1;
}

export async function stop({ config, out = console.log }) {
  const p = paths(config);
  const pid = readPid(p.pid);
  if (!pid || !alive(pid)) {
    rmSync(p.pid, { force: true });
    out("not running");
    return 0;
  }
  process.kill(pid, "SIGTERM");
  const deadline = Date.now() + config.drainTimeoutMs + 10000;
  while (alive(pid) && Date.now() < deadline) await Bun.sleep(200);
  if (alive(pid)) {
    out(`pid ${pid} did not stop, sending SIGKILL`);
    process.kill(pid, "SIGKILL");
  }
  rmSync(p.pid, { force: true });
  out(`stopped pid ${pid}`);
  return 0;
}
