// psbun-serve configuration from PSBUN_* environment variables. GPL-3.0-or-later.
// No secrets are read here: TLS material is passed by file path only.

export class ConfigError extends Error {
  constructor(message) {
    super(message);
    this.name = "ConfigError";
  }
}

const fail = (name, rule, value) => {
  throw new ConfigError(`${name}: expected ${rule}, got "${value}"`);
};

function int(env, name, fallback, min, max) {
  const raw = env[name];
  if (raw === undefined) return fallback;
  const rule = max === undefined ? `int >= ${min}` : `int ${min}-${max}`;
  if (!/^-?\d+$/.test(raw)) fail(name, rule, raw);
  const value = Number(raw);
  if (value < min || (max !== undefined && value > max)) fail(name, rule, raw);
  return value;
}

function str(env, name, fallback) {
  const raw = env[name];
  if (raw === undefined) return fallback;
  if (raw === "") fail(name, "non-empty string", raw);
  return raw;
}

function oneOf(env, name, fallback, options) {
  const raw = env[name];
  if (raw === undefined) return fallback;
  if (!options.includes(raw)) fail(name, options.join("|"), raw);
  return raw;
}

export function loadConfig(env = process.env) {
  const healthPath = env.PSBUN_HEALTH_PATH ?? "/healthz";
  if (healthPath !== "" && !healthPath.startsWith("/"))
    fail("PSBUN_HEALTH_PATH", '"" or a path starting with /', healthPath);
  const cert = env.PSBUN_TLS_CERT_FILE;
  const key = env.PSBUN_TLS_KEY_FILE;
  if (cert && !key) fail("PSBUN_TLS_KEY_FILE", "set together with PSBUN_TLS_CERT_FILE", key ?? "");
  if (key && !cert) fail("PSBUN_TLS_CERT_FILE", "set together with PSBUN_TLS_KEY_FILE", cert ?? "");
  return Object.freeze({
    port: int(env, "PSBUN_PORT", undefined, 0, 65535),
    hostname: str(env, "PSBUN_HOSTNAME", undefined),
    idleTimeout: int(env, "PSBUN_IDLE_TIMEOUT_S", 10, 0, 255),
    maxRequestBodySize: int(env, "PSBUN_MAX_BODY_BYTES", 16777216, 1),
    requestTimeoutMs: int(env, "PSBUN_REQUEST_TIMEOUT_MS", 30000, 0),
    drainTimeoutMs: int(env, "PSBUN_DRAIN_TIMEOUT_MS", 25000, 0),
    maxInflight: int(env, "PSBUN_MAX_INFLIGHT", 128, 1),
    maxRssBytes: int(env, "PSBUN_MAX_RSS_MB", 384, 16) * 1048576,
    maxFds: int(env, "PSBUN_MAX_FDS", 1024, 16),
    healthPath,
    logLevel: oneOf(env, "PSBUN_LOG_LEVEL", "info", ["debug", "info", "warn", "error"]),
    ignoreSighup: oneOf(env, "PSBUN_IGNORE_SIGHUP", "0", ["0", "1"]) === "1",
    stateDir: str(env, "PSBUN_STATE_DIR", `${process.cwd()}/.psbun`),
    bunPath: str(env, "PSBUN_BUN_PATH", process.execPath),
    startTimeoutMs: int(env, "PSBUN_START_TIMEOUT_MS", 30000, 1000),
    monitorIntervalMs: int(env, "PSBUN_MONITOR_INTERVAL_MS", 1000, 100),
    workers: int(env, "PSBUN_WORKERS", 1, 1, 8),
    tls: cert ? { cert: Bun.file(cert), key: Bun.file(key) } : undefined,
  });
}
