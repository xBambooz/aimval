import assert from 'node:assert/strict';
import { randomBytes, createHmac } from 'node:crypto';
import { createSocket } from 'node:dgram';
import { once } from 'node:events';
import { createServer } from 'node:http';
import { mkdtempSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { test } from 'node:test';
import { spawn, spawnSync } from 'node:child_process';
import { fileURLToPath } from 'node:url';
import { createLobby } from '../lobby.mjs';
import { gameUdpVersion } from '../community.mjs';

const key = () => randomBytes(32).toString('hex');
const host = key(), other = key(), official = key();
const settings = { name: 'Test host', capacity: 64, map: 'ascent', abilities: false,
    allowedAgents: [], forceDefaultModel: false, gameUdpVersion };
const won = { wins: 1, losses: 0, kills: 1, deaths: 0, draws: 0, hits: 2, headshots: 1 };
const lost = { wins: 0, losses: 1, kills: 0, deaths: 1, draws: 0, hits: 0, headshots: 0 };

async function fixture(t, rateLimit = 30) {
    const stateDirectory = mkdtempSync(join(tmpdir(), 'aimval-public-'));
    t.after(() => rmSync(stateDirectory, { recursive: true, force: true }));
    const udp = createSocket('udp4');
    udp.bind(0, '127.0.0.1');
    await once(udp, 'listening');
    t.after(() => udp.close());
    let version = gameUdpVersion;
    udp.on('message', (packet, peer) => {
        assert.equal(packet.length, 1024);
        assert.equal(packet.toString('ascii', 0, 16), 'AIMVAL_STATUS v1');
        udp.send(JSON.stringify({ gameUdpVersion: version }), peer.port, peer.address);
    });
    const port = udp.address().port;
    let clock = Date.UTC(2026, 2, 31, 23, 59, 55);
    let base, lobby;
    const discord = { origin: 'https://example.test', clientId: key(), clientSecret: key(),
        async fetch(url, init) {
            if (url.endsWith('/token')) return Response.json({ access_token: init.body.get('code') });
            return Response.json({ id: init.headers.Authorization.slice(7), username: '<Test>',
                avatar: 'abc_123' });
        } };
    async function start() {
        if (lobby) await new Promise(resolve => lobby.server.close(resolve));
        lobby = createLobby({ secret: official, address: '127.0.0.1', gamePort: port,
            rateLimit, approvedHashes: { ascent: 'a'.repeat(64) },
            now: () => clock, stateDirectory, discord, listGameRooms: async () => [{
                id: '4152454e410000000000000000000000', mode: 'arena', map: 'ascent', humans: 1, capacity: 8
            }] });
        lobby.listen(0);
        await once(lobby.server, 'listening');
        base = 'http://127.0.0.1:' + lobby.server.address().port + '/aimval/lobby/';
    }
    await start();
    t.after(() => new Promise(resolve => lobby.server.close(resolve)));
    async function call(path, body, token, expected = 200) {
        const response = await fetch(base + path, body ? { method: 'POST',
            headers: token ? { Authorization: 'Bearer ' + token } : {}, body: JSON.stringify(body) } : {});
        const raw = await response.text();
        assert.equal(response.status, expected, path + ' ' + raw);
        for (const secret of [host, other, official, discord.clientSecret]) assert(!raw.includes(secret));
        return body ? JSON.parse(raw) : raw;
    }
    const account = (body, token, status) => call('account', body, token, status);
    async function login(person) {
        const { url, key } = await account({ op: 'login' });
        const state = new URL(url).searchParams.get('state');
        assert.deepEqual(await account({ op: 'poll', key }), { pending: true });
        await call('callback?state=' + state + '&code=' + person);
        await call('callback?state=' + state + '&code=' + person, null, null, 400);
        const result = await account({ op: 'poll', key });
        await account({ op: 'poll', key }, null, 410);
        return result;
    }
    return { call, account, login, start, stateDirectory, lobbyPort: new URL(base).port, config: { ...settings, port, sceneHash: 'a'.repeat(64) },
        advance: ms => { clock += ms; }, mismatch: () => { version = 'old'; },
        send: (body, token = host, status) => call('community', body, token, status) };
}

test('website navigation and room joins have independent bounded budgets', async t => {
    const { call, advance } = await fixture(t, 1);
    for (let i = 0; i < 2; ++i)
        for (const path of ['standings', 'site.css', 'site.js', 'host', 'me', 'profile.js']) await call(path);
    await call('host', null, null, 429);
    await call('join', { code: 'ARENA2' });
    await call('join', { code: 'ARENA2' }, null, 429);
    advance(60000);
    await call('host');
    await call('join', { code: 'ARENA2' });
});

test('UDP discovery, full refusal, scoped game token, expiry, withdrawal and version rejection', async t => {
    const { send, call, config, advance, mismatch } = await fixture(t);
    const register = { ...config, op: 'register' };
    await send(register, null, 401);
    await send({ ...register, visibility: 'private' }, host, 400);
    await send({ ...register, sceneHash: undefined, approved: true, revision: 1 }, host, 403);
    await send({ ...register, sceneHash: key() }, host, 403);
    await send({ ...register, map: 'duality' }, host, 403);
    const { code } = await send(register);
    const list = async () => (await call('party', { op: 'list' })).rooms;
    assert.equal((await call('party', { op: 'list' })).discordAvailable, true);
    assert.equal((await list())[1].address, '127.0.0.1');
    await send({ op: 'withdraw', code }, other, 404);
    await send({ ...config, code, op: 'heartbeat', count: 64 });
    await call('join', { code }, null, 409);
    await send({ ...config, code, op: 'heartbeat', count: 3, secondsLeft: 45 });
    assert.equal((await call('party', { op: 'join', name: 'Guest', code })).started, true);
    assert.equal((await call('join', { code, describe: true })).token, undefined);
    const { token, session, port } = await call('join', { code });
    assert.equal(port, config.port);
    assert.equal(session, token.slice(32, 64));
    assert.equal(token.slice(80), createHmac('sha256', host).update('AimVal room token v1')
        .update(Buffer.from(token.slice(0, 80), 'hex')).digest('hex').slice(0, 32));
    advance(46000);
    assert.equal((await list()).length, 1);
    await call('join', { code }, null, 404);
    await send({ op: 'withdraw', code: (await send(register)).code });
    assert.equal((await list()).length, 1);
    mismatch();
    await send(register, host, 409);
});

test('owner commands require confirmation, expire and keep previous settings on failure', async t => {
    const { send, call, config, advance } = await fixture(t);
    const manage = (body, token = host, status) => call('manage', body, token, status);
    const poll = { op: 'poll', running: false, settings: { ...config, visibility: 'private' } };
    await send(poll);
    await send(poll, other);
    const command = { op: 'command', action: 'configure', settings: { ...poll.settings, name: 'New' } };
    await manage(command, host, 400);
    command.confirm = true;
    await manage({ ...command, settings: { ...command.settings, abilities: true, allowedAgents: ['none'] } }, host, 400);
    await manage({ ...command, settings: { ...command.settings, abilities: true, allowedAgents: [] } }, host, 400);
    command.settings = { ...command.settings, abilities: true, allowedAgents: ['jett', 'iso'] };
    await manage({ ...command, action: 'shell' }, host, 400);
    await manage(command);
    assert.deepEqual((await send(poll, other)).commands, []);
    const [{ id }] = (await send(poll)).commands;
    await send({ op: 'ack', id, ok: true }, other, 409);
    await send({ op: 'ack', id, ok: false });
    assert.equal((await manage({ op: 'status' })).settings.name, config.name);
    await manage({ ...command, action: 'start' });
    const [start] = (await send(poll)).commands;
    advance(61000);
    await send({ op: 'ack', id: start.id, ok: true }, host, 409);
    assert.match(await call('host'), /name="allowedAgents" value="iso">[^]*<span>Iso<\/span>/);
    assert.match(await call('me'), /Sign in with Discord/);
});

test('expired sign-ins and participant sessions cannot be reused', async t => {
    const { account, call, login, advance, send } = await fixture(t);
    const pending = await account({ op: 'login' });
    advance(300000);
    await account({ op: 'poll', key: pending.key }, null, 410);
    const { token } = await login('103');
    const join = async auth => (await call('join', { code: 'ARENA2' }, auth)).session;
    const session = await join(token);
    advance(86400000);
    await send({ op: 'results', code: 'ARENA2', sceneId: 'expired', completed: true, practice: false,
        players: [{ ...won, session }, { ...lost, session: await join() }] }, official, 403);
    advance(29 * 86400000);
    await call('join', { code: 'ARENA2' }, token, 401);
});

test('Discord cancellation, identity, safe profiles and ownership across restart', async t => {
    const { account, login, call, start } = await fixture(t);
    assert.match(await call('callback?state=invalid', null, null, 400),
        /<h1>Sign-in failed<\/h1>[\s\S]*Invalid or expired sign-in/);
    const { url, key } = await account({ op: 'login' });
    await account({ op: 'cancel', key });
    await call('callback?state=' + new URL(url).searchParams.get('state'), null, null, 400);
    const a = await login('101'), b = await login('102');
    assert.notEqual(a.profile.id, b.profile.id);
    assert.equal(a.profile.discordId, '101');
    assert.equal(a.profile.username, '<Test>');
    assert.equal(a.profile.discordAvatar, 'abc_123');
    const update = { ...a.profile, op: 'update', id: b.profile.id, banner: 'Moss', badges: ['Focus'] };
    await account(update, null, 401);
    await account(update, a.token);
    assert.equal((await account({ op: 'me' }, b.token)).profile.banner, 'Tide');
    const html = await call('players/' + a.profile.id);
    assert.match(html, /&lt;Test&gt;/);
    assert(!html.includes(a.token));
    await account({ op: 'logout' }, a.token);
    await account({ op: 'me' }, a.token, 401);
    await start();
    const again = await login('101');
    assert.equal(again.profile.id, a.profile.id);
    assert.equal(again.profile.banner, 'Moss');
});

test('session-bound public results, replay, guests, season rollover, official and persistence', async t => {
    const { send, call, login, config, account, advance, start, stateDirectory } = await fixture(t);
    const { code } = await send({ ...config, op: 'register' });
    const a = await login('201'), b = await login('202');
    const session = async (token, room = code) => (await call('join', { code: room }, token)).session;
    const players = [{ ...won, session: await session(a.token) }, { ...lost, session: await session(b.token) }];
    const result = { op: 'results', code, sceneId: 'one', players, completed: true, practice: false };
    await send(result, other, 403);
    await send({ ...result, practice: true }, host, 400);
    await send({ ...result, players: [{ ...players[0], headshots: 99 }, players[1]] }, host, 400);
    await send({ ...result, players: [{ ...won, session: key() }, players[1]] }, host, 403);
    const recorded = await send(result);
    await send(result, host, 409);
    advance(6000);
    const standings = period => account({ op: 'standings', period });
    assert.equal((await standings()).rows.length, 0);
    assert.equal((await standings('2026-Q1')).rows.length, 2);
    assert.match(await call('standings'), /href="standings\?period=2026-Q1"/);
    assert.match(await call('standings?period=2026-Q1'), /&lt;Test&gt;/);
    const guest = await session();
    assert.deepEqual(await send({ ...result, sceneId: 'guests', players: [
        { ...won, session: guest }, { ...lost, session: await session() }] }), { ok: true, skipped: true });
    assert.deepEqual((await standings()).rows, []);
    const second = await send({ ...config, op: 'register' }, other);
    await send({ ...result, code: second.code, sceneId: 'foreign' }, other, 403);
    await send({ ...result, sceneId: 'two', players: [{ ...players[0], kills: 0 },
        { ...lost, deaths: 0, session: guest }] }, host, 400);
    const draw = { ...lost, losses: 0, deaths: 0, draws: 1 };
    await send({ ...result, sceneId: 'two', players: [
        { ...draw, session: players[0].session }, { ...draw, session: guest }] });
    const { rows } = await standings();
    assert.equal(rows.length, 1);
    assert.equal(rows[0].draws, 1);
    assert.equal(rows[0].kills, 0);
    await send({ ...result, code: 'ARENA2' }, official, 403);
    await send({ ...result, code: 'ARENA2', players: [
        { ...won, session: await session(a.token, 'ARENA2') },
        { ...lost, session: await session(b.token, 'ARENA2') }] }, official);
    await send({ op: 'withdraw', code });
    await send({ ...result, sceneId: 'three' }, host, 403);
    await start();
    assert.equal((await standings('lifetime')).rows[0].wins, 2);
    assert.equal((await standings()).rows[0].headshots, 1);
    assert.match(await call('standings'), /&lt;Test&gt;/);
    const remove = () => spawnSync(process.execPath, [
        fileURLToPath(new URL('../remove-result.mjs', import.meta.url)), recorded.key
    ], { windowsHide: true, env: { STATE_DIRECTORY: stateDirectory, SystemRoot: process.env.SystemRoot } });
    assert.equal(remove().status, 0);
    assert.equal(remove().status, 1);
    await start();
    assert.equal((await standings('lifetime')).rows[0].wins, 1);
    assert.deepEqual((await standings('2026-Q1')).rows, []);
});

test('official result relay consumes scene lines without printing participant sessions', async t => {
    const { call, login, account, lobbyPort, stateDirectory } = await fixture(t);
    const { token } = await login('301');
    const joinArena = async auth => (await call('join', { code: 'ARENA2' }, auth)).session;
    const scene = { completed: true, practice: false, sceneId: 'official-1', players: [
        { ...won, session: await joinArena(token) }, { ...lost, session: await joinArena() }] };
    const replies = [];
    const proxy = createServer(async (req,res) => {
        let body = '';
        for await (const chunk of req) body += chunk;
        const response = await fetch('http://127.0.0.1:' + lobbyPort + req.url, {
            method:'POST',headers:{authorization:req.headers.authorization},body
        });
        replies.push(response.status);
        const data = await response.text();
        if (replies.length === 1) res.destroy();
        else {
            res.writeHead(response.status).end(data);
            child.stdin.end();
        }
    });
    proxy.listen(0,'127.0.0.1');
    await once(proxy,'listening');
    t.after(()=>proxy.close());
    const child = spawn(process.execPath, [fileURLToPath(new URL('../official-results.mjs', import.meta.url))], {
        windowsHide: true, timeout: 8000, env: { PORT: proxy.address().port, AIMVAL_LOBBY_SECRET: official, STATE_DIRECTORY: stateDirectory,
            SystemRoot: process.env.SystemRoot } });
    let output = '';
    for (const stream of [child.stdout, child.stderr]) stream.on('data', bytes => { output += bytes; });
    child.stdin.write('ready\nAimVal result ' + JSON.stringify(scene) + '\n');
    assert.equal((await once(child, 'close'))[0], 0);
    assert.deepEqual(replies,[200,409]);
    assert.equal(output.trim(), 'ready');
    assert.equal((await account({ op: 'standings' })).rows[0].wins, 1);
});

test('main entry point serves public pages without provider credentials', { timeout: 8000 }, async t => {
    const child = spawn(process.execPath, [fileURLToPath(new URL('../main.mjs', import.meta.url))], {
        windowsHide: true, env: { PORT: '0', AIMVAL_LOBBY_SECRET: key(), AIMVAL_GAME_ADDRESS: '127.0.0.1',
            SystemRoot: process.env.SystemRoot } });
    t.after(async () => {
        if (child.exitCode === null && !child.signalCode) {
            const closed = once(child, 'close');
            child.kill();
            await closed;
        }
    });
    const [line] = await once(child.stdout, 'data', { signal: AbortSignal.timeout(5000) });
    const port = /HTTP port (\d+)/.exec(line.toString())[1];
    const base = 'http://127.0.0.1:' + port + '/aimval/lobby/';
    for (const path of ['standings', 'site.css', 'site.js', 'host', 'me', 'profile.js']) {
        const response = await fetch(base + path);
        assert.equal(response.status, 200);
        const content = await response.text();
        assert(content.length > 100);
        if (path === 'me') assert.doesNotMatch(content, /Sign in with Discord|profile\.js/);
    }
    const response = await fetch(base + 'account', { method: 'POST', body: '{"op":"login"}' });
    assert.equal(response.status, 503);
    const list = await fetch(base + 'party', { method: 'POST', body: '{"op":"list"}' });
    assert.equal((await list.json()).discordAvailable, false);
});
