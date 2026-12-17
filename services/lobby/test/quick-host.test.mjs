import assert from 'node:assert/strict';
import { createHmac } from 'node:crypto';
import { once } from 'node:events';
import { test } from 'node:test';
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { cloudflareTurn, loadTurnCredentials } from '../cloudflare-turn.mjs';
import { createLobby } from '../lobby.mjs';

const hostFp = 'sha-256 00:11:22:33:44:55:66:77:88:99:AA:BB:CC:DD:EE:FF:00:11:22:33:44:55:66:77:88:99:AA:BB:CC:DD:EE:FF';
const guestFp = 'sha-256 FF:EE:DD:CC:BB:AA:99:88:77:66:55:44:33:22:11:00:FF:EE:DD:CC:BB:AA:99:88:77:66:55:44:33:22:11:00';

function makeSdp(fingerprint) {
    return [
        'v=0',
        'o=- 1 1 IN IP4 127.0.0.1',
        's=-',
        't=0 0',
        'm=application 9 UDP/DTLS/SCTP webrtc-datachannel',
        'c=IN IP4 0.0.0.0',
        `a=fingerprint:${fingerprint}`,
        'a=setup:actpass',
        'a=mid:0',
        'a=sctp-port:5000'
    ].join('\r\n');
}

async function quickFixture(t, options = {}) {
    let time = 1_700_000_000_000;
    const lobby = createLobby({
        discord: {},
        secret: 'test fixture secret used only in this process',
        address: 'game.example.test',
        gamePort: 7000,
        now: () => time,
        quickHost: options.quickHost === false ? false : {
            iceServers: ['stun:stun.example.test:3478'],
            turnUrls: ['turn:turn.example.test:3478?transport=udp'],
            turn: null,
            turnSecret: 'ephemeral-turn-test-secret-key',
            turnTtlSeconds: 180,
            inviteTtlMs: 30_000,
            signalTtlMs: 30_000,
            ...options.quickHost
        }
    });
    lobby.listen(0);
    await once(lobby.server, 'listening');
    const base = `http://127.0.0.1:${lobby.server.address().port}/aimval/lobby`;
    t.after(() => new Promise(resolve => lobby.server.close(resolve)));
    return {
        advance(ms) { time += ms; },
        async call(route, body) {
            const response = await fetch(base + route, {
                method: body === undefined ? 'GET' : 'POST',
                body: body === undefined ? undefined : JSON.stringify(body)
            });
            return [response.status, await response.json()];
        }
    };
}

test('disabled Quick Host does not expose the signaling endpoint', async t => {
    const { call } = await quickFixture(t, { quickHost: false });
    assert.equal((await call('/quick', { op: 'ice' }))[0], 404);
});

test('anonymous peers get STUN only and cannot reserve more than two rooms', async t => {
    const { call, advance } = await quickFixture(t);
    const [, ice] = await call('/quick', { op: 'ice', relayOnly: false });
    assert.deepEqual(ice.iceServers, [{ urls: ['stun:stun.example.test:3478'] }]);
    assert.equal((await call('/quick', { op: 'ice', relayOnly: true }))[0], 401);
    const create = () => call('/quick', {
        op: 'host', relayOnly: false, name: 'Host', map: 'ascent', fingerprint: hostFp, offer: makeSdp(hostFp)
    });
    for (const code of [200, 200, 429]) assert.equal((await create())[0], code);
    advance(31_000);
    assert.equal((await create())[0], 200);
});

test('failed relay requests leave the invite available for a retry', async t => {
    for (const [accounts, expected] of [[undefined, 401], [{ identity: () => ({ id: 'guest' }) }, 503]]) {
        const { call } = await quickFixture(t, { quickHost: { accounts, turnUrls: ['turns:relay.test:5349', 'turn:relay.test:3478?transport=tcp'] } });
        const [status, host] = await call('/quick', {
            op: 'host', name: 'Host', map: 'ascent', fingerprint: hostFp, offer: makeSdp(hostFp)
        });
        assert.equal(status, 200);
        const join = { op: 'join', invite: host.invite, name: 'Guest', fingerprint: guestFp };
        assert.equal((await call('/quick', { ...join, relayOnly: true }))[0], expected);
        assert.equal((await call('/quick', { ...join, relayOnly: true }))[0], expected, 'seat must not stay claimed');
    }
});

test('quick host creates one-time high-entropy invite, ephemeral TURN, and stays unlisted', async t => {
    const { call } = await quickFixture(t, { quickHost: { accounts: { identity: () => ({ id: 'test' }) } } });
    const [status, hosted] = await call('/quick', {
        op: 'host', relayOnly: false,
        name: 'HostPlayer',
        color: 2,
        map: 'ascent',
        weapon: 'vandal',
        fingerprint: hostFp.toLowerCase(),
        offer: makeSdp(hostFp),
        candidates: ['a=candidate:1 1 UDP 2122252543 192.0.2.1 50000 typ host']
    });
    assert.equal(status, 200);
    assert.match(hosted.invite, /^[A-Za-z0-9_-]{24}$/);
    assert.match(hosted.hostTicket, /^[0-9a-f]{48}$/);
    assert.equal(hosted.iceServers, undefined);
    const [, ice] = await call('/quick', { op: 'ice', relayOnly: false });
    assert.equal(ice.iceServers.length, 2);
    assert.deepEqual(ice.iceServers[0], { urls: ['stun:stun.example.test:3478'] });
    const turn = ice.iceServers[1];
    const [, relay] = await call('/quick', { op: 'ice', relayOnly: true });
    assert.equal(relay.iceServers.length, 1);
    assert.deepEqual(relay.iceServers[0].urls, turn.urls);
    assert.notEqual(relay.iceServers[0].username, turn.username);
    assert.deepEqual(turn.urls, ['turn:turn.example.test:3478?transport=udp']);
    assert.equal(turn.ttl, 180);
    const expectedCred = createHmac('sha1', 'ephemeral-turn-test-secret-key')
        .update(turn.username).digest('base64');
    assert.equal(turn.credential, expectedCred);

    const [listStatus, listed] = await call('/party', { op: 'list' });
    assert.equal(listStatus, 200);
    assert.equal(listed.rooms.length, 0);

    const [joinStatus, joined] = await call('/quick', {
        op: 'join', relayOnly: false,
        invite: `aimval://quick/${hosted.invite}`,
        name: 'GuestPlayer',
        color: 5,
        fingerprint: guestFp
    });
    assert.equal(joinStatus, 200);
    assert.equal(joined.map, 'ascent');
    assert.equal(joined.weapon, 'vandal');
    assert.equal(joined.hostName, 'HostPlayer');
    assert.equal(joined.hostColor, 2);
    assert.equal(joined.hostFingerprint, hostFp);
    assert.equal(joined.candidates.length, 1);

    // One-time invite rejects second join.
    const [replayStatus, replay] = await call('/quick', {
        op: 'join', relayOnly: false,
        invite: hosted.invite,
        name: 'ThirdWheel',
        fingerprint: guestFp
    });
    assert.equal(replayStatus, 409);
    assert.match(replay.error, /already used/i);
});

test('quick host binds DTLS fingerprints, rejects media SDPs, and exchanges trickle ICE', async t => {
    const { call } = await quickFixture(t);

    // Rejects mismatched fingerprint in offer.
    const [badOffer] = await call('/quick', {
        op: 'host', relayOnly: false,
        name: 'Host',
        map: 'ascent',
        weapon: 'vandal',
        fingerprint: hostFp,
        offer: makeSdp(guestFp)
    });
    assert.equal(badOffer, 400);

    // Rejects non-datachannel SDP.
    const [badMedia] = await call('/quick', {
        op: 'host', relayOnly: false,
        name: 'Host',
        map: 'ascent',
        weapon: 'vandal',
        fingerprint: hostFp,
        offer: makeSdp(hostFp).replace('m=application 9 UDP/DTLS/SCTP webrtc-datachannel', 'm=audio 9 UDP/TLS/RTP/SAVPF 111')
    });
    assert.equal(badMedia, 400);
    for (const offer of [
        makeSdp(hostFp).replace('webrtc-datachannel', 'other'),
        makeSdp(hostFp) + '\r\nm=application 9 UDP/DTLS/SCTP webrtc-datachannel',
        makeSdp(hostFp) + '\rm=audio 9 UDP/TLS/RTP/SAVPF 111'
    ]) {
        const [status] = await call('/quick', {
            op: 'host', relayOnly: false, name: 'Host', map: 'ascent', fingerprint: hostFp, offer
        });
        assert.equal(status, 400);
    }

    const [, hosted] = await call('/quick', {
        op: 'host', relayOnly: false,
        name: 'Host',
        map: 'ascent',
        weapon: 'phantom',
        fingerprint: hostFp,
        offer: makeSdp(hostFp)
    });
    const [, joined] = await call('/quick', {
        op: 'join', relayOnly: false,
        invite: hosted.invite,
        name: 'Guest',
        fingerprint: guestFp
    });

    // Guest answer with wrong fingerprint is rejected.
    const [wrongAnswer] = await call('/quick', {
        op: 'signal',
        invite: hosted.invite,
        ticket: joined.guestTicket,
        answer: makeSdp(hostFp)
    });
    assert.equal(wrongAnswer, 400);
    // A rejected candidate batch must leave the single answer slot available.
    const [invalidBatch] = await call('/quick', {
        op: 'signal', invite: hosted.invite, ticket: joined.guestTicket,
        answer: makeSdp(guestFp), candidates: ['invalid']
    });
    assert.equal(invalidBatch, 400);

    // Valid answer + candidate succeeds.
    const [okSignal] = await call('/quick', {
        op: 'signal',
        invite: hosted.invite,
        ticket: joined.guestTicket,
        answer: makeSdp(guestFp),
        candidates: ['a=candidate:2 1 UDP 12345 198.51.100.2 50001 typ srflx']
    });
    assert.equal(okSignal, 200);

    // Duplicate answer rejected.
    const [dupAnswer] = await call('/quick', {
        op: 'signal',
        invite: hosted.invite,
        ticket: joined.guestTicket,
        answer: makeSdp(guestFp)
    });
    assert.equal(dupAnswer, 409);

    // Host polls answer and guest candidate with cursor.
    const [pollStatus, poll1] = await call('/quick', {
        op: 'poll',
        invite: hosted.invite,
        ticket: hosted.hostTicket,
        cursor: 0
    });
    assert.equal(pollStatus, 200);
    assert.equal(poll1.claimed, true);
    assert.equal(poll1.guestFingerprint, guestFp);
    assert.equal(poll1.candidates.length, 1);
    assert.equal(poll1.nextCursor, 1);

    const [, poll2] = await call('/quick', {
        op: 'poll',
        invite: hosted.invite,
        ticket: hosted.hostTicket,
        cursor: poll1.nextCursor
    });
    assert.equal(poll2.candidates.length, 0);
    assert.equal(poll2.nextCursor, 1);
});

test('quick host enforces ticket auth, expiration, and close cleanup', async t => {
    const { call, advance } = await quickFixture(t);
    const [, hosted] = await call('/quick', {
        op: 'host', relayOnly: false,
        name: 'Host',
        map: 'ascent',
        weapon: 'vandal',
        fingerprint: hostFp,
        offer: makeSdp(hostFp)
    });

    const [badTicket] = await call('/quick', {
        op: 'poll',
        invite: hosted.invite,
        ticket: '0'.repeat(48)
    });
    assert.equal(badTicket, 403);

    const [closeStatus, closed] = await call('/quick', {
        op: 'close',
        invite: hosted.invite,
        ticket: hosted.hostTicket
    });
    assert.equal(closeStatus, 200);
    assert.equal(closed.closed, true);

    const [afterClose] = await call('/quick', {
        op: 'join', relayOnly: false,
        invite: hosted.invite,
        name: 'Guest',
        fingerprint: guestFp
    });
    assert.equal(afterClose, 404);

    // Expiration sweep.
    const [, hosted2] = await call('/quick', {
        op: 'host', relayOnly: false,
        name: 'Host2',
        map: 'ascent',
        weapon: 'vandal',
        fingerprint: hostFp,
        offer: makeSdp(hostFp)
    });
    advance(31_000);
    const [expiredJoin] = await call('/quick', {
        op: 'join', relayOnly: false,
        invite: hosted2.invite,
        name: 'Guest',
        fingerprint: guestFp
    });
    assert.equal(expiredJoin, 404);
});

function fakeTurn(calls = { generated: [], revoked: [] }, { fail = false, delay = 0 } = {}) {
    return {
        calls,
        async generate(ttl, identifier) {
            if (delay) await new Promise(resolve => setTimeout(resolve, delay));
            if (fail) throw new Error('provider down');
            const username = `user${calls.generated.length}`;
            calls.generated.push({ ttl, identifier, username });
            return { urls: ['turn:turn.cloudflare.com:3478?transport=udp'], username, credential: 'secret' + username };
        },
        async revoke(username) { calls.revoked.push(username); }
    };
}

const signedIn = id => ({ identity: request => ({ id: request.headers['x-test-account'] ?? id }) });
const hostBody = extra => ({ op: 'host', name: 'Host', map: 'ascent', fingerprint: hostFp, offer: makeSdp(hostFp), ...extra });

test('managed TURN issues short-lived credentials only to signed-in players and never exposes the key', async t => {
    const turn = fakeTurn();
    const { call } = await quickFixture(t, { quickHost: { turn, accounts: signedIn('p1'), turnTtlSeconds: 99999 } });
    const [status, ice] = await call('/quick', { op: 'ice' });
    assert.equal(status, 200);
    assert.deepEqual(ice.iceServers, [{
        urls: ['turn:turn.cloudflare.com:3478?transport=udp'], username: 'user0', credential: 'secretuser0', ttl: 7200
    }]);
    assert.equal(turn.calls.generated[0].ttl, 7200);
    assert.match(turn.calls.generated[0].identifier, /^[0-9a-f]{16}$/);
    const anonymous = await quickFixture(t, { quickHost: { turn: fakeTurn() } });
    assert.equal((await anonymous.call('/quick', { op: 'ice' }))[0], 401);
    const stunOnly = (await anonymous.call('/quick', { op: 'ice', relayOnly: false }))[1].iceServers;
    assert.deepEqual(stunOnly, [{ urls: ['stun:stun.example.test:3478'] }]);
});

test('relay is the default and direct play needs both players to ask for it', async t => {
    const { call } = await quickFixture(t, { quickHost: { turn: fakeTurn(), accounts: signedIn('p1') } });
    const join = invite => ({ op: 'join', invite, name: 'Guest', fingerprint: guestFp });
    const relayHost = (await call('/quick', hostBody())) [1];
    const [mismatch, refusal] = await call('/quick', { ...join(relayHost.invite), relayOnly: false });
    assert.equal(mismatch, 409);
    assert.match(refusal.error, /only accepts relay/);
    assert.equal((await call('/quick', { ...join(relayHost.invite), relayOnly: 'no' }))[0], 400);
    const [ok, joined] = await call('/quick', join(relayHost.invite));
    assert.equal(ok, 200);
    assert.equal(joined.relayOnly, true);
    assert.deepEqual(joined.iceServers.map(server => server.username), ['user0']);

    const directHost = (await call('/quick', hostBody({ relayOnly: false }))) [1];
    assert.equal((await call('/quick', { ...join(directHost.invite), relayOnly: true }))[0], 409);
    assert.equal((await call('/quick', join(directHost.invite)))[0], 409);
    const [directOk, direct] = await call('/quick', { ...join(directHost.invite), relayOnly: false });
    assert.equal(directOk, 200);
    assert.equal(direct.relayOnly, false);
});

test('simultaneous joins claim one seat and a provider outage releases it', async t => {
    const slow = fakeTurn(undefined, { delay: 30 });
    const { call } = await quickFixture(t, { quickHost: { turn: slow, accounts: signedIn('p1') } });
    const { invite } = (await call('/quick', hostBody()))[1];
    const join = { op: 'join', invite, name: 'Guest', fingerprint: guestFp };
    const results = await Promise.all([call('/quick', join), call('/quick', join), call('/quick', join)]);
    assert.deepEqual(results.map(([status]) => status).sort(), [200, 409, 409]);
    assert.equal(slow.calls.generated.length, 1);

    const down = fakeTurn(undefined, { fail: true });
    const outage = await quickFixture(t, { quickHost: { turn: down, accounts: signedIn('p1'), turnLimits: { breakerFailures: 99 } } });
    const hosted = (await outage.call('/quick', hostBody()))[1];
    const retry = { op: 'join', invite: hosted.invite, name: 'Guest', fingerprint: guestFp };
    assert.equal((await outage.call('/quick', retry))[0], 503);
    assert.equal((await outage.call('/quick', retry))[0], 503);
});

test('relay issuance is capped per account, per address, per day and by the kill switch', async t => {
    const cases = [
        [{ perAccountHour: 2 }, 429],
        [{ perAddressHour: 2 }, 429],
        [{ perDay: 2 }, 503],
        [{ perAccountHour: 99, perAddressHour: 99 }, 200]
    ];
    for (const [turnLimits, expected] of cases) {
        const turn = fakeTurn();
        const { call, advance } = await quickFixture(t, { quickHost: { turn, accounts: signedIn('p1'), turnLimits } });
        const statuses = [];
        for (let i = 0; i < 3; ++i) statuses.push((await call('/quick', { op: 'ice' }))[0]);
        assert.equal(statuses[2], expected, JSON.stringify(turnLimits));
        if (expected !== 200) {
            assert.equal(turn.calls.generated.length, 2);
            advance(3_600_001);
            if (turnLimits.perDay === undefined) assert.equal((await call('/quick', { op: 'ice' }))[0], 200);
            else assert.equal((await call('/quick', { op: 'ice' }))[0], 503);
            advance(86_400_000);
            assert.equal((await call('/quick', { op: 'ice' }))[0], 200);
        }
    }
    const killed = await quickFixture(t, { quickHost: { turn: fakeTurn(), accounts: signedIn('p1'), turnKill: true } });
    assert.equal((await killed.call('/quick', { op: 'ice', relayOnly: true }))[0], 503);
});

test('repeated provider failures open a circuit breaker and closing a room revokes credentials', async t => {
    const failing = fakeTurn(undefined, { fail: true });
    const outage = await quickFixture(t, { quickHost: { turn: failing, accounts: signedIn('p1'),
        turnLimits: { breakerFailures: 2, breakerMs: 10_000 } } });
    for (let i = 0; i < 4; ++i) assert.equal((await outage.call('/quick', { op: 'ice' }))[0], 503);
    assert.equal(failing.calls.generated.length, 0);

    const turn = fakeTurn();
    const { call } = await quickFixture(t, { quickHost: { turn, accounts: signedIn('p1') } });
    await call('/quick', { op: 'ice' });
    const hosted = (await call('/quick', hostBody()))[1];
    assert.deepEqual(turn.calls.revoked, []);
    await call('/quick', { op: 'close', invite: hosted.invite, ticket: hosted.hostTicket });
    assert.deepEqual(turn.calls.revoked, ['user0']);
});

test('Cloudflare provider sends the key only to Cloudflare and keeps UDP relays', async () => {
    const keyId = 'a'.repeat(32);
    const token = 'k'.repeat(64);
    assert.equal(cloudflareTurn({ keyId: 'short', token }), null);
    assert.equal(cloudflareTurn({ keyId, token: 'short' }), null);
    const seen = [];
    const reply = body => async (url, options) => {
        seen.push({ url, options });
        return { ok: body !== null, status: body === null ? 500 : 201, json: async () => body };
    };
    const good = { iceServers: [{ urls: ['stun:stun.cloudflare.com:3478'] }, {
        urls: ['turn:turn.cloudflare.com:3478?transport=udp', 'turn:turn.cloudflare.com:3478?transport=tcp',
            'turns:turn.cloudflare.com:5349?transport=tcp', 'turn:turn.cloudflare.com:443?transport=udp',
            'turn:evil.example:3478?transport=udp'],
        username: 'u', credential: 'c'
    }] };
    const provider = cloudflareTurn({ keyId, token, fetchImpl: reply(good) });
    assert.deepEqual(await provider.generate(600, 'abc'), {
        urls: ['turn:turn.cloudflare.com:3478?transport=udp', 'turn:turn.cloudflare.com:443?transport=udp'],
        username: 'u', credential: 'c'
    });
    assert.equal(seen[0].url,
        `https://rtc.live.cloudflare.com/v1/turn/keys/${keyId}/credentials/generate-ice-servers`);
    assert.equal(seen[0].options.headers.Authorization, 'Bearer ' + token);
    assert.equal(seen[0].options.redirect, 'error');
    assert.deepEqual(JSON.parse(seen[0].options.body), { ttl: 600, customIdentifier: 'abc' });
    await provider.revoke('a/b');
    assert.equal(seen[1].url,
        `https://rtc.live.cloudflare.com/v1/turn/keys/${keyId}/credentials/a%2Fb/revoke`);
    for (const bad of [null, { iceServers: [] }, { iceServers: [{ urls: ['turns:turn.cloudflare.com:443?transport=tcp'], username: 'u', credential: 'c' }] }]) {
        await assert.rejects(cloudflareTurn({ keyId, token, fetchImpl: reply(bad) }).generate(60, 'x'),
            error => !error.message.includes(token));
    }
});

test('capabilities report relay availability and follow the kill switch', async t => {
    const on = await quickFixture(t, { quickHost: { turn: fakeTurn() } });
    assert.deepEqual((await on.call('/quick', { op: 'caps' }))[1],
        { version: 1, available: true, relay: true, guest: true, signInRequired: false, modes: ['relay', 'direct'] });
    const off = await quickFixture(t, { quickHost: { turn: fakeTurn(), turnKill: true } });
    const caps = (await off.call('/quick', { op: 'caps' }))[1];
    assert.equal(caps.relay, false);
    assert.equal(caps.signInRequired, true);
    assert.equal((await off.call('/quick', { op: 'guest' }))[0], 503);
    const none = await quickFixture(t, { quickHost: { turn: null, turnUrls: [] } });
    assert.equal((await none.call('/quick', { op: 'caps' }))[1].relay, false);
});

test('guest sessions are bounded to one room, a few credentials and a short life', async t => {
    const turn = fakeTurn();
    const { call, advance } = await quickFixture(t, { quickHost: { turn, guestTtlMs: 60_000 } });
    const [status, session] = await call('/quick', { op: 'guest' });
    assert.equal(status, 200);
    assert.match(session.guestToken, /^[0-9a-f]{48}$/);
    const guestToken = session.guestToken;
    assert.equal((await call('/quick', { op: 'ice', guestToken: 'bad' }))[0], 401);
    assert.equal((await call('/quick', { op: 'ice' }))[0], 401);
    const [iceStatus, ice] = await call('/quick', { op: 'ice', guestToken });
    assert.equal(iceStatus, 200);
    assert.equal(ice.iceServers[0].username, 'user0');

    const hosted = (await call('/quick', hostBody({ guestToken })))[1];
    assert.match(hosted.invite, /^[A-Za-z0-9_-]{24}$/);
    const [busy] = await call('/quick', hostBody({ guestToken }));
    assert.equal(busy, 429);

    // Credential cap: two more succeed (three total), then the guest is refused.
    assert.equal((await call('/quick', { op: 'ice', guestToken }))[0], 200);
    assert.equal((await call('/quick', { op: 'ice', guestToken }))[0], 200);
    assert.equal((await call('/quick', { op: 'ice', guestToken }))[0], 429);

    await call('/quick', { op: 'close', invite: hosted.invite, ticket: hosted.hostTicket });
    assert.equal((await call('/quick', { op: 'ice', guestToken }))[0], 401, 'closing a room ends the guest');
    assert.equal(turn.calls.revoked.length, 3);

    const second = (await call('/quick', { op: 'guest' }))[1].guestToken;
    advance(61_000);
    assert.equal((await call('/quick', { op: 'ice', guestToken: second }))[0], 401);
});

test('guest issuance is limited per address and per day', async t => {
    const perAddress = await quickFixture(t, { quickHost: { turn: fakeTurn(), turnLimits: { guestAddressHour: 2 } } });
    const codes = [];
    for (let i = 0; i < 3; ++i) codes.push((await perAddress.call('/quick', { op: 'guest' }))[0]);
    assert.deepEqual(codes, [200, 200, 429]);
    const perDay = await quickFixture(t, { quickHost: { turn: fakeTurn(), turnLimits: { guestsPerDay: 1 } } });
    assert.equal((await perDay.call('/quick', { op: 'guest' }))[0], 200);
    assert.equal((await perDay.call('/quick', { op: 'guest' }))[0], 503);
});

test('systemd credentials load from CREDENTIALS_DIRECTORY and fail closed when unusable', async t => {
    const dir = mkdtempSync(join(tmpdir(), 'aimval-cred-'));
    t.after(() => rmSync(dir, { recursive: true, force: true }));
    const keyId = 'b'.repeat(32);
    const secret = 'dummy-secret-' + 'x'.repeat(40);
    assert.equal(loadTurnCredentials(undefined), null, 'no directory means unconfigured');
    assert.equal(loadTurnCredentials(dir), null, 'empty directory means unconfigured');
    writeFileSync(join(dir, 'cf-turn-key-id'), keyId + '\n');
    assert.deepEqual(loadTurnCredentials(dir), { broken: true }, 'half configured is broken');
    writeFileSync(join(dir, 'cf-turn-key-token'), secret + '\n');
    assert.deepEqual(loadTurnCredentials(dir), { keyId, token: secret });
    writeFileSync(join(dir, 'cf-turn-key-token'), 'short');
    assert.deepEqual(loadTurnCredentials(dir), { broken: true });
    writeFileSync(join(dir, 'cf-turn-key-token'), secret);
    writeFileSync(join(dir, 'cf-turn-key-id'), 'not-a-key-id');
    assert.deepEqual(loadTurnCredentials(dir), { broken: true });

    // A broken value disables relay with a redacted log, and nothing weaker takes over.
    const logged = [];
    const original = console.error;
    console.error = (...args) => logged.push(args.join(' '));
    let provider;
    try { provider = cloudflareTurn({ credentials: loadTurnCredentials(dir) }); } finally { console.error = original; }
    assert(!logged.join('\n').includes(secret) && !logged.join('\n').includes('not-a-key-id'));
    await assert.rejects(provider.generate(60, 'x'), error => !error.message.includes(secret));
    const { call } = await quickFixture(t, { quickHost: { turn: provider, accounts: signedIn('p1') } });
    assert.equal((await call('/quick', { op: 'caps' }))[1].relay, false);
    assert.equal((await call('/quick', { op: 'guest' }))[0], 503);
    assert.equal((await call('/quick', { op: 'ice', relayOnly: true }))[0], 503);
});

test('the deploy unit does not put TURN credentials in the environment', () => {
    const unit = readFileSync(new URL('../deploy/aimval-lobby.service', import.meta.url), 'utf8');
    assert.doesNotMatch(unit, /CF_TURN|TURN_KEY|TURN_SECRET/);
});
