// Runs a loopback game server with the always-on arena, the real Node lobby and the real client.
// The client joins ARENA2 alone (the waiting HUD), then a netbot joins and pairs with it (a fight).
// Needs a windowed GPU session; the client window goes to monitor 2 and takes no input.
// Usage: node tools/server/capture-arena.mjs [build-root] [capture-folder]
import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import { randomBytes } from 'node:crypto';
import { once } from 'node:events';
import { cpSync, existsSync, mkdirSync, mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { join, resolve } from 'node:path';
import { setTimeout as delay } from 'node:timers/promises';
import { createLobby } from '../../services/lobby/lobby.mjs';

const root = resolve(process.argv[2] ?? 'build/release');
const shots = resolve(process.argv[3] ?? 'build/validation/arena');
const exe = (kind, name) => resolve(root, 'apps', kind, name + '.exe');
const configFile = resolve(root, 'apps', 'server', 'aimval-server.json');
if (existsSync(configFile)) throw new Error(`Refusing to replace ${configFile}`);
writeFileSync(configFile, JSON.stringify({ arena: { map: 'ascent', weapon: 'vandal', capacity: 8 } }));
mkdirSync(shots, { recursive: true });
mkdirSync('build/tmp', { recursive: true });
const cwd = mkdtempSync(join(resolve('build/tmp'), 'arena-capture-'));
cpSync('data/rulesets', join(cwd, 'data/rulesets'), { recursive: true });
mkdirSync(join(cwd, 'data/duels'), { recursive: true });
for (const file of ['ascent.draft.json', 'bot-ranks.json'])
    cpSync(join('data/duels', file), join(cwd, 'data/duels', file));
const appdata = join(cwd, 'appdata');
mkdirSync(appdata);

const secret = randomBytes(32).toString('hex');
const host = '127.0.0.1';
const upstream = process.env.AIMVAL_UPSTREAM ?? resolve('.upstream/open-aim');
const server = spawn(exe('server', 'aimval_server'), ['--loopback', '--port', '0', '--dev-duel-drafts'], {
    cwd, windowsHide: true,
    env: { ...process.env, AIMVAL_UPSTREAM: upstream, AIMVAL_LOBBY_SECRET: secret,
        AIMVAL_ADMIN_BIND: host, AIMVAL_ADMIN_PORT: '0' }
});
const exited = once(server, 'close');
let output = '';
server.stdout.setEncoding('utf8').on('data', chunk => { output += chunk; });
server.stderr.setEncoding('utf8').on('data', () => {});
let lobby;
let client;
let bot;
try {
    const deadline = AbortSignal.timeout(15000);
    let ports;
    while (!ports) {
        const game = /AimVal server ready on UDP port (\d+)/.exec(output);
        const admin = /AimVal room admin ready on UDP port (\d+)/.exec(output);
        if (game && admin) ports = { game: Number(game[1]), admin: Number(admin[1]) };
        else await once(server.stdout, 'data', { signal: deadline });
    }
    lobby = createLobby({ secret, address: host, gamePort: ports.game, adminHost: host,
        adminPort: ports.admin });
    lobby.listen(0);
    await once(lobby.server, 'listening');
    const base = `http://${host}:${lobby.server.address().port}/aimval/lobby`;
    const post = async (path, body) => {
        const response = await fetch(`${base}/${path}`, { method: 'POST', body: JSON.stringify(body),
            headers: { 'Content-Type': 'application/json' } });
        return [response.status, await response.json()];
    };
    const [, listed] = await post('party', { op: 'list' });
    assert.equal(listed.rooms[0].code, 'ARENA2', JSON.stringify(listed));
    assert.equal(listed.rooms[0].arena, true);
    assert.equal(listed.rooms[0].capacity, 8);
    const [joinStatus, described] = await post('join', { code: 'ARENA2', describe: true });
    assert.equal(joinStatus, 200, JSON.stringify(described));
    console.log('Lobby lists', JSON.stringify(listed.rooms[0]));

    client = spawn(exe('client', 'aimval'), ['--join', 'ARENA2', '--smoke', '--monitor', '2',
        '--no-capture', '--reflex', 'off', '--fps-cap', '60', '--frames', '2400',
        '--out', join(cwd, 'report.json')], {
        cwd, windowsHide: false,
        env: { ...process.env, APPDATA: appdata, AIMVAL_LOBBY_URL: base, AIMVAL_TEST_ARENA_SHOT: shots,
            AIMVAL_UPSTREAM: upstream }
    });
    console.log('Client pid', client.pid);
    const clientExit = once(client, 'close');
    const waiting = join(shots, 'waiting.png');
    for (let i = 0; i < 120 && !existsSync(waiting); ++i) await delay(500);
    assert.ok(existsSync(waiting), 'No waiting capture');
    console.log('Waiting capture', waiting);

    // The Duel bot is a real client that stays in the arena until it is killed.
    bot = spawn(exe('bot', 'aimval_bot'), ['--join', 'ARENA2', '--rank', 'iron', '--seed', '1'], {
        cwd, windowsHide: true, env: { ...process.env, AIMVAL_LOBBY_URL: base }
    });
    let botText = '';
    bot.stdout.setEncoding('utf8').on('data', chunk => { botText += chunk; });
    bot.stderr.setEncoding('utf8').on('data', chunk => { botText += chunk; });
    console.log('Bot pid', bot.pid);
    const paired = join(shots, 'paired.png');
    for (let i = 0; i < 120 && !existsSync(paired); ++i) await delay(500);
    if (!existsSync(paired)) console.log('Bot output:', botText.slice(-1500), '\nServer output:', output.slice(-1500));
    assert.ok(existsSync(paired), 'No paired capture');
    console.log('Paired capture', paired);
    bot.kill();
    client.kill();
    await Promise.all([once(bot, 'close'), clientExit]);
} finally {
    if (bot?.exitCode === null && bot.signalCode === null) bot.kill();
    if (client?.exitCode === null && client.signalCode === null) { const closed = once(client, 'close'); client.kill(); await closed; }
    server.stdin.end('stop\n');
    setTimeout(() => { if (server.exitCode === null) server.kill(); }, 3000).unref();
    await exited;
    lobby?.server.close();
    rmSync(configFile, { force: true });
    rmSync(cwd, { recursive: true, force: true, maxRetries: 10, retryDelay: 300 });
}
// Open lobby sockets and timers must not hold the script open.
process.exit(0);
