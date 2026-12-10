#!/usr/bin/env node
// Captures player hit shapes over the 3P model for the movement states A8 covers.
//
// Two loopback clients play a private Duel. The observer client (B) walks forward and dumps its
// frames plus the opponent's shapes with AIMVAL_FRAME_DUMP and AIMVAL_TEST_SHAPE_DUMP. The target
// client (A) walks, strafes, crouch walks or bunny hops. No real mouse, keyboard or focus is used.
//
//   node tools/render/capture-hit-shapes.mjs <build-root> <out-folder> [state ...]
//
// Then tools/render/overlay-hit-shapes.mjs draws the recorded shapes over each picked frame.
import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import { randomBytes } from "node:crypto";
import { once } from "node:events";
import { cpSync, existsSync, mkdirSync, mkdtempSync, readdirSync, rmSync, writeFileSync } from "node:fs";
import { join, resolve } from "node:path";
import { setTimeout as delay } from "node:timers/promises";
import { createLobby } from "../../services/lobby/lobby.mjs";

const repo = process.cwd();
const root = resolve(process.argv[2] ?? "build/release");
const outRoot = resolve(process.argv[3] ?? "build/validation/hit-shapes-anim");
const only = process.argv.slice(4);
const exe = (kind, name) => resolve(root, "apps", kind, name + (process.platform === "win32" ? ".exe" : ""));
const scenarios = {
    walk: { walk: "forward", crouch: false, jump: false },
    strafe: { walk: "right", crouch: false, jump: false },
    crouch: { walk: "forward", crouch: true, jump: false },
    jump: { walk: "forward", crouch: false, jump: true },
};
const names = only.length ? only : Object.keys(scenarios);
const host = "127.0.0.1";
const secret = randomBytes(32).toString("hex");
const cwd = mkdtempSync(join(resolve("build/tmp"), "hit-shapes-"));
cpSync(join(repo, "data/rulesets"), join(cwd, "data/rulesets"), { recursive: true });
mkdirSync(join(cwd, "data/duels"), { recursive: true });
for (const file of ["ascent.draft.json", "bot-ranks.json"]) {
    const source = join(repo, "data/duels", file);
    if (existsSync(source)) cpSync(source, join(cwd, "data/duels", file));
}
const assets = {
    AIMVAL_PACK_ROOT: process.env.AIMVAL_PACK_ROOT ?? join(repo, "assets-local/content"),
    AIMVAL_UPSTREAM: process.env.AIMVAL_UPSTREAM ?? join(repo, ".upstream/open-aim"),
    AIMVAL_ASSETS: process.env.AIMVAL_ASSETS ?? join(repo, "assets-local"),
};

function start(name, args, env) {
    const child = spawn(exe(name.includes("client") ? "client" : name, name.includes("client") ? "aimval" : "aimval_" + name),
        args, { cwd, windowsHide: false, env: { ...process.env, ...env } });
    let output = "";
    let errors = "";
    for (const stream of [child.stdout, child.stderr]) {
        stream?.setEncoding("utf8");
        stream?.on("data", (chunk) => { output += chunk; errors += chunk; });
    }
    child.stdin?.on("error", () => {});
    const closed = new Promise((done) => child.once("close", (code) => done(code)));
    return { child, closed, output: () => output, errors: () => errors };
}

async function waitForPorts(server) {
    const deadline = AbortSignal.timeout(20000);
    for (;;) {
        const game = /AimVal server ready on UDP port (\d+)/.exec(server.output());
        const admin = /AimVal room admin ready on UDP port (\d+)/.exec(server.output());
        if (game && admin) return { game: Number(game[1]), admin: Number(admin[1]) };
        await once(server.child.stdout, "data", { signal: deadline });
    }
}

function countFrames(folder) {
    return existsSync(folder) ? readdirSync(folder).filter((f) => f.endsWith(".png")).length : 0;
}

function startClient(label, code, base, state, folder, extra) {
    const appdata = join(cwd, "appdata-" + label);
    mkdirSync(appdata, { recursive: true });
    const env = {
        ...assets,
        APPDATA: appdata,
        AIMVAL_LOBBY_URL: base,
        AIMVAL_FRAME_DUMP: folder,
        AIMVAL_FRAME_DUMP_FPS: "60",
        AIMVAL_TEST_SHAPE_DUMP: folder,
        AIMVAL_TEST_SHAPE_LABEL: label,
        ...extra,
    };
    if (state.crouch) env.AIMVAL_TEST_CROUCH = "1";
    if (state.jump) env.AIMVAL_TEST_JUMP = "1";
    const args = ["--join", code, "--smoke", "--monitor", "2", "--no-capture", "--reflex", "off",
        "--fps-cap", "60", "--frames", "1200", "--auto-walk", state.walk, "20",
        "--out", join(cwd, "report-" + label + ".json")];
    return start("client", args, env);
}

const server = start("server", ["--loopback", "--port", "0", "--dev-duel-drafts"], {
    AIMVAL_LOBBY_SECRET: secret,
    AIMVAL_UPSTREAM: assets.AIMVAL_UPSTREAM,
    AIMVAL_ADMIN_BIND: host,
    AIMVAL_ADMIN_PORT: "0",
});
let lobby;
const started = [];
let exitCode = 0;
try {
    const ports = await waitForPorts(server);
    lobby = createLobby({ secret, address: host, gamePort: ports.game, adminHost: host,
        adminPort: ports.admin });
    lobby.listen(0);
    await once(lobby.server, "listening");
    const base = `http://${host}:${lobby.server.address().port}/aimval/lobby`;
    console.log("lobby", base);

    for (const name of names) {
        const state = scenarios[name];
        assert.ok(state, "Unknown scenario " + name);
        console.log(name, "create room");
        const response = await fetch(base + "/rooms", { method: "POST",
            signal: AbortSignal.timeout(120000), headers: { "Content-Type": "application/json" },
            body: JSON.stringify({ map: "ascent", mode: "duels" }) });
        console.log(name, "room response", response.status);
        assert.equal(response.status, 201, await response.clone().text());
        const { code } = await response.json();
        const folder = join(outRoot, name);
        rmSync(folder, { recursive: true, force: true });
        mkdirSync(folder, { recursive: true });
        console.log(name, "room", code);
        const observer = startClient("observer", code, base,
            { walk: "forward", crouch: false, jump: false }, folder, {});
        started.push(observer);
        await delay(4000);
        const target = startClient("target", code, base, state, join(cwd, "unused-" + name), {});
        started.push(target);
        let last = -1;
        for (let i = 0; i < 60; ++i) {
            await delay(1000);
            const count = countFrames(folder);
            if (count >= 240 && count === last) break;
            last = count;
        }
        console.log(name, "frames", countFrames(folder));
        for (const client of [target, observer]) {
            if (client.child.exitCode === null) client.child.kill();
        }
        for (const client of [target, observer]) {
            const code = await client.closed;
            console.log(name, "client exit", code);
            if (code !== null && code !== 0) exitCode = code;
        }
        started.length = 0;
        await delay(1500);
        const overlay = spawn(process.execPath, [join(repo, "tools/render/overlay-hit-shapes.mjs"),
            folder, join(folder, "crop"), "--pick", "3"], { cwd: repo, windowsHide: true,
            stdio: "inherit" });
        const overlayCode = await new Promise((done) => overlay.once("close", done));
        if (overlayCode !== 0) exitCode = overlayCode;
    }
} catch (error) {
    console.error("server output:", server.output());
    console.error("server errors:", server.errors());
    throw error;
} finally {
    for (const client of started) {
        if (client.child.exitCode === null) client.child.kill();
    }
    server.child.stdin?.end("stop\n");
    await Promise.race([server.closed, delay(4000)]);
    if (server.child.exitCode === null) server.child.kill();
    lobby?.server.close();
    rmSync(cwd, { recursive: true, force: true, maxRetries: 10, retryDelay: 300 });
}
process.exit(exitCode);
