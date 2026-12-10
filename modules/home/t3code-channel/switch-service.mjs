import { spawnSync } from "node:child_process";
import { randomUUID } from "node:crypto";
import { copyFile, mkdir, open, readFile, rename, rm, writeFile } from "node:fs/promises";
import http from "node:http";
import path from "node:path";
import { resolveActivityDatabase } from "./active-database.mjs";
import { isPersonalRenumbering } from "./renumbering.mjs";

const [baseDir, expectedVersion, targetVersion, unit = "t3code.service", option] = process.argv.slice(2);
if (option !== undefined && option !== "--allow-personal-renumbering") {
  throw new Error(`Unknown option: ${option}`);
}
const renumbering = option === "--allow-personal-renumbering"
  && isPersonalRenumbering(expectedVersion, targetVersion);
const exactVersion = /^\d+\.\d+\.\d+(?:-[0-9A-Za-z-]+(?:\.[0-9A-Za-z-]+)*)?$/;

const compareVersions = (left, right) => {
  const parse = (version) => {
    const separator = version.indexOf("-");
    const core = separator === -1 ? version : version.slice(0, separator);
    return {
      core: core.split(".").map(BigInt),
      prerelease: separator === -1 ? null : version.slice(separator + 1).split("."),
    };
  };
  const x = parse(left);
  const y = parse(right);
  for (let index = 0; index < 3; index += 1) {
    if (x.core[index] !== y.core[index]) return x.core[index] < y.core[index] ? -1 : 1;
  }
  if (x.prerelease === null || y.prerelease === null) {
    return x.prerelease === y.prerelease ? 0 : x.prerelease === null ? 1 : -1;
  }
  const length = Math.max(x.prerelease.length, y.prerelease.length);
  for (let index = 0; index < length; index += 1) {
    const xPart = x.prerelease[index];
    const yPart = y.prerelease[index];
    if (xPart === undefined || yPart === undefined) return xPart === yPart ? 0 : xPart === undefined ? -1 : 1;
    if (xPart === yPart) continue;
    const xNumeric = /^\d+$/.test(xPart);
    const yNumeric = /^\d+$/.test(yPart);
    if (xNumeric && yNumeric) return BigInt(xPart) < BigInt(yPart) ? -1 : 1;
    if (xNumeric !== yNumeric) return xNumeric ? -1 : 1;
    return xPart < yPart ? -1 : 1;
  }
  return 0;
};

if (!baseDir || !exactVersion.test(expectedVersion ?? "") || !exactVersion.test(targetVersion ?? "")) {
  throw new Error("Usage: switch-service.mjs BASE_DIR EXPECTED_VERSION TARGET_VERSION [UNIT]");
}
if (compareVersions(targetVersion, expectedVersion) <= 0 && !renumbering) {
  throw new Error(`Target version ${targetVersion} must be newer than ${expectedVersion}`);
}

const statePath = path.join(baseDir, "runtime/service-state.json");
const dbPath = resolveActivityDatabase(path.join(baseDir, "userdata/state.sqlite"));
const sentinelPath = path.join(baseDir, "runtime/versions", targetVersion, ".install-complete");
const sleep = (milliseconds) => new Promise((resolve) => setTimeout(resolve, milliseconds));
const log = (message) => process.stdout.write(`${new Date().toISOString()} ${message}\n`);

const writeState = async (state) => {
  const temporaryPath = `${statePath}.switch-${process.pid}`;
  const handle = await open(temporaryPath, "wx", 0o600);
  try {
    await handle.writeFile(`${JSON.stringify(state, null, 2)}\n`);
    await handle.sync();
  } finally {
    await handle.close();
  }
  await rename(temporaryPath, statePath);
  const directory = await open(path.dirname(statePath), "r");
  try {
    await directory.sync();
  } finally {
    await directory.close();
  }
};

const httpReady = () =>
  new Promise((resolve) => {
    const request = http.get("http://127.0.0.1:3773/", (response) => {
      response.resume();
      resolve(response.statusCode === 200);
    });
    request.setTimeout(2_000, () => request.destroy());
    request.on("error", () => resolve(false));
  });

const current = JSON.parse(await readFile(statePath, "utf8"));
if (![2, 3, 4].includes(current.protocol) || current.activeVersion !== expectedVersion) {
  throw new Error(`Unexpected active service state: ${JSON.stringify(current)}`);
}
if ((await readFile(sentinelPath, "utf8")).trim() !== targetVersion) {
  throw new Error(`Candidate sentinel does not match ${targetVersion}`);
}

const executable = path.join(baseDir, "runtime/versions", targetVersion, "t3");
const launcherProtocolOf = async (file) => {
  const bytes = await readFile(file);
  const marker = Buffer.from("SERVICE_LAUNCHER_PROTOCOL = ");
  const at = bytes.indexOf(marker);
  const digits = at === -1 ? null : /^\d+/.exec(bytes.subarray(at + marker.length, at + marker.length + 4).toString("latin1"));
  if (digits !== null) return Number(digits[0]);
  // Minified builds inline the constant. The newest protocol a build supports is the last
  // number in its `isSupportedLauncherProtocol=e=>e===3||e===4` check.
  const check = /isSupportedLauncherProtocol=\w+=>\w+===\d+(?:\|\|\w+===\d+)*/.exec(bytes.toString("latin1"));
  const protocols = check === null ? [] : [...check[0].matchAll(/===(\d+)/g)].map((match) => Number(match[1]));
  if (protocols.length === 0) throw new Error(`Could not read the launcher protocol of ${file}`);
  return Math.max(...protocols);
};
const targetProtocol = await launcherProtocolOf(executable);

const backupPath = `${statePath}.before-${targetVersion}.json`;
await copyFile(statePath, backupPath);
if (targetProtocol > current.protocol) {
  // The launcher survives self-updates, and a child built for a newer launcher
  // protocol rejects the old launcher's startup context. Point the unit at the
  // candidate's own launcher instead of running a trial. The channel drop-in
  // from the protocol-2 upgrade goes too: newer launchers repoint the unit
  // itself after each update, and the drop-in would override that.
  const version = spawnSync(executable, ["--version"], { encoding: "utf8" });
  if (version.status !== 0 || version.stdout.trim() !== `t3 v${targetVersion}`) {
    throw new Error("Native candidate version verification failed");
  }
  const control = (action) => {
    const result = spawnSync("systemctl", ["--user", action, ...(action === "daemon-reload" ? [] : [unit])], { encoding: "utf8" });
    if (result.status !== 0) throw new Error(`${action} failed: ${result.stderr || result.stdout}`);
  };
  const unitPath = path.join(process.env.HOME, ".config/systemd/user", unit);
  const dropIn = path.join(process.env.HOME, ".config/systemd/user", `${unit}.d`, "channel-runtime.conf");
  const previousUnit = await readFile(unitPath, "utf8");
  let previousDropIn;
  try { previousDropIn = await readFile(dropIn); }
  catch (error) { if (error.code !== "ENOENT") throw error; }
  const execStart = /^ExecStart=.*$/m;
  if (!execStart.test(previousUnit)) throw new Error(`${unitPath} has no ExecStart line`);
  const quoted = '"' + executable.replaceAll('\\', '\\\\').replaceAll('"', '\\"').replaceAll('%', '%%') + '"';
  const nextUnit = previousUnit.replace(execStart, () => `ExecStart=${quoted} __service-launcher`);
  // Held only until the new launcher serves, so a failed start can roll back.
  const databaseBackup = `${backupPath}.database-${randomUUID()}`;
  await mkdir(databaseBackup, { mode: 0o700 });
  const files = ["state.sqlite", "state.sqlite-wal", "state.sqlite-shm", "statev2.sqlite", "statev2.sqlite-wal", "statev2.sqlite-shm"];
  const saved = new Set();
  control("stop");
  try {
    for (const file of files) {
      try { await copyFile(path.join(baseDir, "userdata", file), path.join(databaseBackup, file)); saved.add(file); }
      catch (error) { if (error.code !== "ENOENT" || file === path.basename(dbPath)) throw error; }
    }
  } catch (error) {
    control("start");
    await rm(databaseBackup, { recursive: true, force: true });
    throw error;
  }
  try {
    await writeFile(unitPath, nextUnit);
    await rm(dropIn, { force: true });
    await writeState({ protocol: targetProtocol, activeVersion: targetVersion });
    control("daemon-reload");
    control("start");
    for (let attempt = 0; attempt < 90; attempt += 1) {
      if (await httpReady()) {
        await rm(databaseBackup, { recursive: true, force: true });
        log(`SUCCESS: moved the launcher to protocol ${targetProtocol} and ${targetVersion}.`);
        process.exit(0);
      }
      await sleep(2_000);
    }
    throw new Error("The native service did not become ready");
  } catch (error) {
    control("stop");
    for (const file of files) {
      const destination = path.join(baseDir, "userdata", file);
      if (saved.has(file)) await copyFile(path.join(databaseBackup, file), destination);
      else await rm(destination, { force: true });
    }
    await writeFile(unitPath, previousUnit);
    if (previousDropIn !== undefined) {
      await mkdir(path.dirname(dropIn), { recursive: true });
      await writeFile(dropIn, previousDropIn, { mode: 0o600 });
    }
    await writeState(current);
    control("daemon-reload");
    control("start");
    await rm(databaseBackup, { recursive: true, force: true });
    throw error;
  }
}
if (renumbering) {
  // The existing launcher rejects descending versions even in a trial record.
  // Stop first and preserve SQLite plus its sidecars for a consistent rollback.
  const control = (action) => {
    const result = spawnSync("systemctl", ["--user", action, unit], { encoding: "utf8" });
    if (result.status !== 0) throw new Error(`${action} failed: ${result.stderr || result.stdout}`);
  };
  const databaseBackup = `${backupPath}.database-${randomUUID()}`;
  await mkdir(databaseBackup, { mode: 0o700 });
  control("stop");
  const saved = [];
  try {
    for (const suffix of ["", "-wal", "-shm"]) {
      try {
        await copyFile(`${dbPath}${suffix}`, path.join(databaseBackup, `state.sqlite${suffix}`));
        saved.push(suffix);
      } catch (error) {
        if (suffix === "" || error.code !== "ENOENT") throw error;
      }
    }
  } catch (error) {
    control("start");
    throw error;
  }
  log(`Renumbering backup: ${databaseBackup}`);
  try {
    await writeState({ protocol: current.protocol, activeVersion: targetVersion });
    control("start");
    for (let attempt = 0; attempt < 90; attempt += 1) {
      if (await httpReady()) {
        log(`SUCCESS: renumbered to ${targetVersion}; HTTP is ready.`);
        process.exit(0);
      }
      await sleep(2_000);
    }
    throw new Error("Renumbered server did not become ready.");
  } catch (error) {
    control("stop");
    for (const suffix of ["", "-wal", "-shm"]) {
      if (saved.includes(suffix)) {
        await copyFile(path.join(databaseBackup, `state.sqlite${suffix}`), `${dbPath}${suffix}`);
      } else {
        await rm(`${dbPath}${suffix}`, { force: true });
      }
    }
    await writeState(current);
    control("start");
    throw error;
  }
}
const updateId = randomUUID();
await writeState({
  protocol: current.protocol,
  activeVersion: expectedVersion,
  update: {
    id: updateId,
    fromVersion: expectedVersion,
    targetVersion,
    dbPath,
    status: "pending",
  },
});
log(`Recorded pending update ${updateId}.`);

const restart = spawnSync("systemctl", ["--user", "restart", unit], { encoding: "utf8" });
if (restart.status !== 0) {
  throw new Error(`systemctl restart failed: ${restart.stderr || restart.stdout}`);
}
log("Restarted the service launcher.");

for (let attempt = 0; attempt < 90; attempt += 1) {
  await sleep(2_000);
  const state = JSON.parse(await readFile(statePath, "utf8"));
  const update = state.update;
  if (state.activeVersion === targetVersion && update?.id === updateId && update.status === "committed") {
    for (let healthAttempt = 0; healthAttempt < 30; healthAttempt += 1) {
      if (await httpReady()) {
        log(`SUCCESS: ${targetVersion} committed and HTTP is ready.`);
        process.exit(0);
      }
      await sleep(1_000);
    }
    throw new Error("The candidate committed but HTTP did not become ready.");
  }
  if (
    state.activeVersion === expectedVersion &&
    update?.id === updateId &&
    (update.status === "rolled-back" || update.status === "failed")
  ) {
    throw new Error(`Candidate ${update.status}: ${update.reason ?? "unspecified reason"}`);
  }
}

throw new Error("Timed out waiting for the service launcher trial outcome.");
