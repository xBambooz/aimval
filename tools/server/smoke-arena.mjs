// Starts a loopback aimval_server with the always-on arena and joins 3 netbots to it.
// Usage: node tools/server/smoke-arena.mjs [build-root]
import assert from 'node:assert/strict';
import { execFile, spawn } from 'node:child_process';
import { randomBytes } from 'node:crypto';
import { once } from 'node:events';
import { cpSync, existsSync, mkdirSync, mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { join, resolve } from 'node:path';
import { setTimeout as delay } from 'node:timers/promises';
import { promisify } from 'node:util';
import { arenaRoomId, issueRoomToken, listRooms } from './rooms.mjs';

const run = promisify(execFile);
const root = resolve(process.argv[2] ?? 'build/dev');
const suffix = process.platform === 'win32' ? '.exe' : '';
const exe = name => resolve(root, 'apps', name, `aimval_${name}${suffix}`);
const configFile = resolve(root, 'apps', 'server', 'aimval-server.json');
if (existsSync(configFile)) throw new Error(`Refusing to replace ${configFile}`);
writeFileSync(configFile, JSON.stringify({
    arena: { map: 'ascent', weapon: 'vandal', capacity: 8 }
}));
// The arena pairs into Duel scenes, so the server needs the rulesets and the Ascent draft scenes.
mkdirSync('build/tmp', { recursive: true });
const cwd = mkdtempSync(join(resolve('build/tmp'), 'arena-smoke-'));
cpSync('data/rulesets', join(cwd, 'data/rulesets'), { recursive: true });
mkdirSync(join(cwd, 'data/duels'), { recursive: true });
cpSync('data/duels/ascent.draft.json', join(cwd, 'data/duels/ascent.draft.json'));
const upstream = process.env.AIMVAL_UPSTREAM ?? resolve('.upstream/open-aim');

const secret = randomBytes(32).toString('hex');
const server = spawn(exe('server'), ['--loopback', '--port', '0', '--dev-duel-drafts'], {
    cwd, windowsHide: true,
    env: { ...process.env, AIMVAL_UPSTREAM: upstream, AIMVAL_LOBBY_SECRET: secret, AIMVAL_ADMIN_BIND: '127.0.0.1',
        AIMVAL_ADMIN_PORT: '0' }
});
const exited = once(server, 'close');
const host = '127.0.0.1';
let output = '';
let errors = '';
server.stdout.setEncoding('utf8').on('data', chunk => { output += chunk; });
server.stderr.setEncoding('utf8').on('data', chunk => { errors += chunk; });

async function waitForPorts() {
    const deadline = AbortSignal.timeout(15000);
    while (true) {
        const game = /AimVal server ready on UDP port (\d+)\r?\n/.exec(output);
        const admin = /AimVal room admin ready on UDP port (\d+)\r?\n/.exec(output);
        if (game && admin) return { game: Number(game[1]), admin: Number(admin[1]) };
        await once(server.stdout, 'data', { signal: deadline });
    }
}

try {
    const ports = await Promise.race([
        waitForPorts(),
        exited.then(([code]) => { throw new Error(`Server exited with code ${code}: ${errors}`); })
    ]);
    const list = () => listRooms({ host, port: ports.admin, secret });
    const arena = rooms => rooms.find(room => room.id === arenaRoomId);
    const idle = arena(await list());
    assert.ok(idle, 'The arena is not listed');
    assert.deepEqual([idle.mode, idle.map, idle.weapon, idle.humans, idle.capacity],
        ['arena', 'ascent', 'vandal', 0, 8]);

    let peak = 0;
    const watch = setInterval(async () => {
        try { peak = Math.max(peak, arena(await list())?.humans ?? 0); } catch { /* retry */ }
    }, 100);
    const bots = [];
    for (const script of [0, 1, 0]) {
        bots.push(run(exe('netbot'), ['--join', host, String(ports.game), String(script)], {
            timeout: 45_000, windowsHide: true,
            env: { ...process.env, AIMVAL_ROOM_TOKEN: issueRoomToken({ secret, room: arenaRoomId }) }
        }));
        await delay(300);
    }
    const results = await Promise.allSettled(bots);
    clearInterval(watch);
    const joined = new Map();
    for (const result of results) {
        if (result.status === 'rejected') throw result.reason;
        const { stdout } = result.value;
        const id = /^Joined as (\d+)$/m.exec(stdout)?.[1];
        assert.ok(id, stdout);
        joined.set(id, /^Saw peer (\d+)$/m.exec(stdout)?.[1] ?? null);
        console.log(stdout.trim().split(/\r?\n/).filter(line => /^(Joined|Saw|Received)/.test(line))
            .join(' | '));
    }
    assert.equal(joined.size, 3);
    const paired = [...joined.entries()].filter(([, peer]) => peer);
    if (paired.length !== 2) console.log(output, errors);
    assert.equal(paired.length, 2, 'Exactly two of three players should have an opponent');
    for (const [id, peer] of paired) {
        assert.ok(joined.has(peer) && peer !== id, `Peer ${peer} is not another player`);
    }
    assert.equal(peak, 3, `The arena listed ${peak} players at most`);
    for (let i = 0; i < 40 && arena(await list())?.humans !== 0; ++i) await delay(250);
    assert.equal(arena(await list())?.humans, 0, 'Leavers should free the arena');

    server.stdin.end('stop\n');
    const stopDeadline = setTimeout(() => server.kill(), 3000);
    try {
        const [code] = await exited;
        assert.equal(code, 0, errors);
    } finally {
        clearTimeout(stopDeadline);
    }
    console.log('Arena smoke passed: 3 players joined, 2 were paired, the third waited.');
} finally {
    if (server.exitCode === null) server.kill();
    await exited;
    rmSync(configFile, { force: true });
    rmSync(cwd, { recursive: true, force: true });
}
