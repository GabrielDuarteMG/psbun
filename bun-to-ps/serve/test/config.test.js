import { describe, expect, test } from "bun:test";
import { ConfigError, loadConfig } from "../src/config.js";

describe("loadConfig defaults", () => {
  const c = loadConfig({});
  test("values", () => {
    expect(c.port).toBeUndefined();
    expect(c.hostname).toBeUndefined();
    expect(c.idleTimeout).toBe(10);
    expect(c.maxRequestBodySize).toBe(16777216);
    expect(c.requestTimeoutMs).toBe(30000);
    expect(c.drainTimeoutMs).toBe(25000);
    expect(c.maxInflight).toBe(128);
    expect(c.maxRssBytes).toBe(384 * 1048576);
    expect(c.maxFds).toBe(1024);
    expect(c.healthPath).toBe("/healthz");
    expect(c.logLevel).toBe("info");
    expect(c.ignoreSighup).toBe(false);
    expect(c.stateDir).toBe(`${process.cwd()}/.psbun`);
    expect(c.bunPath).toBe(process.execPath);
    expect(c.startTimeoutMs).toBe(30000);
    expect(c.monitorIntervalMs).toBe(1000);
    expect(c.workers).toBe(1);
    expect(c.tls).toBeUndefined();
  });
  test("frozen", () => expect(Object.isFrozen(c)).toBe(true));
});

describe("loadConfig parsing", () => {
  test("overrides", () => {
    const c = loadConfig({
      PSBUN_PORT: "8787", PSBUN_HOSTNAME: "0.0.0.0", PSBUN_IDLE_TIMEOUT_S: "0", PSBUN_MAX_RSS_MB: "16",
      PSBUN_HEALTH_PATH: "", PSBUN_LOG_LEVEL: "debug", PSBUN_IGNORE_SIGHUP: "1", PSBUN_WORKERS: "8",
    });
    expect(c.port).toBe(8787);
    expect(c.hostname).toBe("0.0.0.0");
    expect(c.idleTimeout).toBe(0);
    expect(c.maxRssBytes).toBe(16 * 1048576);
    expect(c.healthPath).toBe("");
    expect(c.logLevel).toBe("debug");
    expect(c.ignoreSighup).toBe(true);
    expect(c.workers).toBe(8);
  });
  test("tls by path", () => {
    const c = loadConfig({ PSBUN_TLS_CERT_FILE: "/tmp/c.pem", PSBUN_TLS_KEY_FILE: "/tmp/k.pem" });
    expect(c.tls.cert.name).toBe("/tmp/c.pem");
    expect(c.tls.key.name).toBe("/tmp/k.pem");
  });
});

describe("loadConfig errors", () => {
  const cases = [
    ["PSBUN_PORT", "65536", "int 0-65535"],
    ["PSBUN_PORT", "x", "int 0-65535"],
    ["PSBUN_HOSTNAME", "", "non-empty string"],
    ["PSBUN_IDLE_TIMEOUT_S", "256", "int 0-255"],
    ["PSBUN_IDLE_TIMEOUT_S", "1.5", "int 0-255"],
    ["PSBUN_MAX_BODY_BYTES", "0", "int >= 1"],
    ["PSBUN_REQUEST_TIMEOUT_MS", "-1", "int >= 0"],
    ["PSBUN_DRAIN_TIMEOUT_MS", "abc", "int >= 0"],
    ["PSBUN_MAX_INFLIGHT", "0", "int >= 1"],
    ["PSBUN_MAX_RSS_MB", "15", "int >= 16"],
    ["PSBUN_MAX_FDS", "8", "int >= 16"],
    ["PSBUN_HEALTH_PATH", "healthz", "\"\" or a path starting with /"],
    ["PSBUN_LOG_LEVEL", "trace", "debug|info|warn|error"],
    ["PSBUN_IGNORE_SIGHUP", "yes", "0|1"],
    ["PSBUN_STATE_DIR", "", "non-empty string"],
    ["PSBUN_BUN_PATH", "", "non-empty string"],
    ["PSBUN_START_TIMEOUT_MS", "999", "int >= 1000"],
    ["PSBUN_MONITOR_INTERVAL_MS", "99", "int >= 100"],
    ["PSBUN_WORKERS", "9", "int 1-8"],
  ];
  for (const [name, value, rule] of cases) {
    test(`${name}=${JSON.stringify(value)}`, () => {
      expect(() => loadConfig({ [name]: value })).toThrow(new ConfigError(`${name}: expected ${rule}, got "${value}"`));
      try {
        loadConfig({ [name]: value });
      } catch (err) {
        expect(err).toBeInstanceOf(ConfigError);
      }
    });
  }
  test("tls needs both", () => {
    expect(() => loadConfig({ PSBUN_TLS_CERT_FILE: "/c" })).toThrow(
      'PSBUN_TLS_KEY_FILE: expected set together with PSBUN_TLS_CERT_FILE, got ""',
    );
    expect(() => loadConfig({ PSBUN_TLS_KEY_FILE: "/k" })).toThrow(
      'PSBUN_TLS_CERT_FILE: expected set together with PSBUN_TLS_KEY_FILE, got ""',
    );
  });
});
