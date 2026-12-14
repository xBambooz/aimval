import assert from 'node:assert/strict';
import { createHmac } from 'node:crypto';
import { once } from 'node:events';
import { test } from 'node:test';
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
    const [, ice] = await call('/quick', { op: 'ice' });
    assert.deepEqual(ice.iceServers, [{ urls: ['stun:stun.example.test:3478'] }]);
    assert.equal((await call('/quick', { op: 'ice', relayOnly: true }))[0], 401);
    const create = () => call('/quick', {
        op: 'host', name: 'Host', map: 'ascent', fingerprint: hostFp, offer: makeSdp(hostFp)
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
        assert.equal((await call('/quick', join))[0], 200);
    }
});

test('quick host creates one-time high-entropy invite, ephemeral TURN, and stays unlisted', async t => {
    const { call } = await quickFixture(t, { quickHost: { accounts: { identity: () => ({ id: 'test' }) } } });
    const [status, hosted] = await call('/quick', {
        op: 'host',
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
    const [, ice] = await call('/quick', { op: 'ice' });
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
        op: 'join',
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
        op: 'join',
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
        op: 'host',
        name: 'Host',
        map: 'ascent',
        weapon: 'vandal',
        fingerprint: hostFp,
        offer: makeSdp(guestFp)
    });
    assert.equal(badOffer, 400);

    // Rejects non-datachannel SDP.
    const [badMedia] = await call('/quick', {
        op: 'host',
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
            op: 'host', name: 'Host', map: 'ascent', fingerprint: hostFp, offer
        });
        assert.equal(status, 400);
    }

    const [, hosted] = await call('/quick', {
        op: 'host',
        name: 'Host',
        map: 'ascent',
        weapon: 'phantom',
        fingerprint: hostFp,
        offer: makeSdp(hostFp)
    });
    const [, joined] = await call('/quick', {
        op: 'join',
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
        op: 'host',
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
        op: 'join',
        invite: hosted.invite,
        name: 'Guest',
        fingerprint: guestFp
    });
    assert.equal(afterClose, 404);

    // Expiration sweep.
    const [, hosted2] = await call('/quick', {
        op: 'host',
        name: 'Host2',
        map: 'ascent',
        weapon: 'vandal',
        fingerprint: hostFp,
        offer: makeSdp(hostFp)
    });
    advance(31_000);
    const [expiredJoin] = await call('/quick', {
        op: 'join',
        invite: hosted2.invite,
        name: 'Guest',
        fingerprint: guestFp
    });
    assert.equal(expiredJoin, 404);
});
