import { createHash, createHmac, randomBytes } from 'node:crypto';
import { cloudflareTurn } from './cloudflare-turn.mjs';
import { mapInfo, weaponInfo } from './catalog.mjs';
import { RequestError, requireValue } from './directory.mjs';

const inviteFormat = /^(?:aimval:\/\/quick\/)?([A-Za-z0-9_-]{20,64})$/;
const fingerprintFormat = /^sha-256 ([0-9a-f]{2}(?::[0-9a-f]{2}){31})$/i;
const ticketFormat = /^[0-9a-f]{48}$/;
const maxCandidates = 32;
const maxCandidateBytes = 256;
const maxSdpBytes = 4096;

function validName(value) {
    const name = typeof value === 'string' ? value.trim() : '';
    if (!name || Array.from(name).length > 24 || /[\p{C}\u2028\u2029]/u.test(name)) {
        throw new RequestError(400, 'Enter a display name of 1 to 24 characters');
    }
    return name;
}

function validColor(value) {
    if (value === undefined) return 0;
    if (!Number.isInteger(value) || value < 0 || value > 7) {
        throw new RequestError(400, 'Invalid player color');
    }
    return value;
}

export function parseInvite(value) {
    if (typeof value !== 'string') throw new RequestError(400, 'Invalid quick invite');
    const match = inviteFormat.exec(value.trim());
    if (!match) throw new RequestError(400, 'Invalid quick invite');
    return match[1];
}

export function normalizeFingerprint(value) {
    if (typeof value !== 'string') throw new RequestError(400, 'Invalid DTLS fingerprint');
    const match = fingerprintFormat.exec(value.trim());
    if (!match) throw new RequestError(400, 'Invalid DTLS fingerprint');
    return 'sha-256 ' + match[1].toUpperCase();
}

function validateSdp(sdp, expectedType, expectedFingerprint) {
    if (typeof sdp !== 'string' || !sdp || Buffer.byteLength(sdp) > maxSdpBytes) {
        throw new RequestError(400, 'Invalid session description');
    }
    if (/[\x00-\x09\x0b\x0c\x0e-\x1f\x7f]/.test(sdp)) {
        throw new RequestError(400, 'Invalid session description');
    }
    const lines = sdp.split(/\r?\n/);
    if (lines.some(line => line.includes('\r'))) {
        throw new RequestError(400, 'Invalid session description');
    }
    let hasApplication = false;
    let foundFingerprint = null;
    for (const line of lines) {
        if (!line) continue;
        if (line.startsWith('m=')) {
            if (hasApplication || !/^m=application \d{1,5} UDP\/DTLS\/SCTP webrtc-datachannel$/.test(line)) {
                throw new RequestError(400, 'Only WebRTC data channels are allowed');
            }
            hasApplication = true;
        }
        if (line.startsWith('a=fingerprint:')) {
            const fp = normalizeFingerprint(line.slice('a=fingerprint:'.length));
            if (foundFingerprint && foundFingerprint !== fp) {
                throw new RequestError(400, 'Inconsistent DTLS fingerprint');
            }
            foundFingerprint = fp;
        }
    }
    if (!hasApplication || !foundFingerprint) {
        throw new RequestError(400, 'Session description requires data channel and DTLS fingerprint');
    }
    if (foundFingerprint !== expectedFingerprint) {
        throw new RequestError(400, 'DTLS fingerprint mismatch');
    }
    if (expectedType && !lines.some(line => line.startsWith('v=0'))) {
        throw new RequestError(400, 'Invalid session description');
    }
    return sdp;
}

function validateCandidates(candidates) {
    if (candidates === undefined) return [];
    requireValue(Array.isArray(candidates) && candidates.length <= maxCandidates,
        'Invalid ICE candidates');
    return candidates.map(candidate => {
        if (typeof candidate !== 'string' || !candidate
            || Buffer.byteLength(candidate) > maxCandidateBytes
            || /[\p{C}]/u.test(candidate)
            || (!candidate.startsWith('candidate:') && !candidate.startsWith('a=candidate:'))) {
            throw new RequestError(400, 'Invalid ICE candidate');
        }
        return candidate;
    });
}

// Relay only unless the player explicitly sends false, so direct play always needs a deliberate choice.
function relayModeOf(body) {
    if (body.relayOnly !== undefined && typeof body.relayOnly !== 'boolean') {
        throw new RequestError(400, 'Invalid connection mode');
    }
    return body.relayOnly !== false;
}

function parseUrls(value, fallback) {
    if (Array.isArray(value)) return value;
    if (typeof value === 'string') {
        return value.split(',').map(item => item.trim()).filter(Boolean);
    }
    return fallback;
}

export function quickHostService({
    now = Date.now,
    maxRooms = 128,
    inviteTtlMs = 120_000,
    signalTtlMs = 120_000,
    iceServers = parseUrls(process.env.AIMVAL_STUN_URLS, ['stun:stun.l.google.com:19302']),
    turnUrls = parseUrls(process.env.AIMVAL_TURN_URLS, []),
    turnSecret = process.env.AIMVAL_TURN_SECRET ?? '',
    turnTtlSeconds = Number(process.env.AIMVAL_TURN_TTL_SECONDS || 300),
    // Managed provider (Cloudflare) wins over the static-secret TURN above.
    turn = cloudflareTurn(),
    turnKill = process.env.AIMVAL_TURN_DISABLED === '1',
    turnLimits = {},
    guestTtlMs = 15 * 60_000,
    accounts
} = {}) {
    const limits = {
        guestAddressHour: 6, guestsPerDay: 500, guestCredentials: 3, maxGuests: 2048,
        perAccountHour: 12, perAddressHour: 24, perDay: 2000, breakerFailures: 5, breakerMs: 60_000,
        ...turnLimits
    };
    const hourly = new Map();
    const issued = new Map();
    const guests = new Map();
    let day = { start: 0, count: 0 };
    let guestDay = { start: 0, count: 0 };
    let failures = 0;
    let breakerUntil = 0;
    const rooms = new Map();
    const stunList = iceServers.filter(url => typeof url === 'string' && /^stun:[^\s@]+$/.test(url));
    // The Windows libjuice backend ignores TCP and TLS TURN servers.
    const turnList = turnUrls.filter(url => typeof url === 'string' &&
        /^turn:[^\s@/?#]+(?:\?transport=udp)?$/.test(url));
    // Managed credentials must outlive the longest duel because an expired key ends the allocation.
    const maxTurnTtl = turn ? 7200 : 900;
    const boundedTurnTtl = Number.isFinite(turnTtlSeconds)
        ? Math.min(maxTurnTtl, Math.max(30, Math.floor(turnTtlSeconds)))
        : 300;

    const principal = (account, address) => account ? 'a:' + account : 'ip:' + address;

    function underHourlyCap(key, cap, time) {
        const recent = (hourly.get(key) ?? []).filter(at => at > time - 3_600_000);
        if (recent.length >= cap) { hourly.set(key, recent); return false; }
        recent.push(time);
        hourly.set(key, recent);
        return true;
    }

    // Order matters: kill switch, circuit breaker, daily budget, then per-source windows.
    function admitRelay(account, address) {
        const time = now();
        if (turnKill || time < breakerUntil) throw new RequestError(503, 'Quick Host relay unavailable');
        if (time - day.start >= 86_400_000) day = { start: time, count: 0 };
        if (day.count >= limits.perDay) throw new RequestError(503, 'Quick Host relay unavailable');
        if (hourly.size > 4096) hourly.clear();
        if (!underHourlyCap('ip:' + address, limits.perAddressHour, time)
            || (account && !underHourlyCap('a:' + account, limits.perAccountHour, time))) {
            throw new RequestError(429, 'Too many relay requests, try again later');
        }
        ++day.count;
    }

    async function issueCloudflare(account, address) {
        const key = principal(account, address);
        if (String(account).startsWith('guest:')) {
            let live = 0;
            for (const item of issued.values()) if (item.key === key) ++live;
            if (live >= limits.guestCredentials) throw new RequestError(429, 'Guest relay limit reached');
        }
        admitRelay(account, address);
        const identifier = createHash('sha256').update(key).digest('hex').slice(0, 16);
        try {
            const credential = await turn.generate(boundedTurnTtl, identifier);
            failures = 0;
            const time = now();
            for (const [name, item] of issued) if (item.expiresAt <= time) issued.delete(name);
            issued.set(credential.username, { key, expiresAt: time + boundedTurnTtl * 1000 });
            return { ...credential, ttl: boundedTurnTtl };
        } catch {
            if (++failures >= limits.breakerFailures) { breakerUntil = now() + limits.breakerMs; failures = 0; }
            throw new RequestError(503, 'Quick Host relay unavailable');
        }
    }

    // shortcut: revokes every live credential of this player, including one for a second room, upgrade
    // by binding credentials to a room ticket if that ever matters.
    function revokeFor(account, address) {
        if (!turn) return;
        const key = principal(account, address);
        for (const [name, item] of issued) {
            if (item.key !== key) continue;
            issued.delete(name);
            turn.revoke(name).catch(() => {});
        }
    }

    const relayReady = () => Boolean(turn) && !turn.broken && !turnKill && now() >= breakerUntil;

    // A guest is one short-lived, address-bound session for one room, never an account.
    function identify(body, request, address) {
        const account = accounts?.identity(request)?.id;
        if (account) return account;
        if (body.guestToken === undefined) return null;
        const guest = typeof body.guestToken === 'string' ? guests.get(body.guestToken) : undefined;
        if (!guest || guest.expiresAt <= now() || guest.address !== address) {
            throw new RequestError(401, 'Guest session expired, start again');
        }
        return guest.id;
    }

    function openGuest(address) {
        const time = now();
        for (const [token, guest] of guests) if (guest.expiresAt <= time) guests.delete(token);
        if (!relayReady()) throw new RequestError(503, 'Quick Host relay unavailable');
        if (time - guestDay.start >= 86_400_000) guestDay = { start: time, count: 0 };
        requireValue(guests.size < limits.maxGuests && guestDay.count < limits.guestsPerDay,
            'Guest sessions are full, sign in instead', 503);
        if (!underHourlyCap('guest:' + address, limits.guestAddressHour, time)) {
            throw new RequestError(429, 'Too many guest sessions, sign in instead');
        }
        ++guestDay.count;
        const token = randomBytes(24).toString('hex');
        guests.set(token, { id: 'guest:' + token.slice(0, 12), address, expiresAt: time + guestTtlMs });
        return { guestToken: token, expiresInMs: guestTtlMs };
    }

    function closeGuest(id) {
        for (const [token, guest] of guests) if (guest.id === id) guests.delete(token);
    }

    function guestBusy(id, time = now()) {
        if (!String(id).startsWith('guest:')) return false;
        for (const room of rooms.values()) {
            if (room.expiresAt > time && (room.hostAccount === id || room.guestAccount === id)) return true;
        }
        return false;
    }

    async function buildIceServers(account, address, relayOnly) {
        const list = relayOnly ? [] : stunList.map(url => ({ urls: [url] }));
        if (relayOnly && !account) throw new RequestError(401, 'Sign in to use relay only');
        if (turn && account) {
            list.push(await issueCloudflare(account, address));
        } else if (!turn && account && turnList.length > 0 && typeof turnSecret === 'string' && turnSecret.length >= 16) {
            const expiry = Math.floor(now() / 1000) + boundedTurnTtl;
            const peer = createHmac('sha256', turnSecret).update(String(account)).digest('hex').slice(0, 16);
            const username = `${expiry}:${peer}.${randomBytes(8).toString('hex')}`;
            const credential = createHmac('sha1', turnSecret).update(username).digest('base64');
            list.push({
                urls: turnList,
                username,
                credential,
                ttl: boundedTurnTtl
            });
        }
        if (relayOnly && !list.length) throw new RequestError(503, 'Quick Host relay unavailable');
        return list;
    }

    function sweep(time = now()) {
        for (const [invite, entry] of rooms) {
            if (entry.expiresAt <= time) rooms.delete(invite);
        }
    }

    function nextInvite() {
        let invite;
        do {
            invite = randomBytes(18).toString('base64url');
        } while (rooms.has(invite));
        return invite;
    }

    async function handle(body, request, address) {
        sweep();
        const { op } = body;
        if (op === 'caps') {
            return {
                version: 1,
                available: true,
                relay: relayReady() || (!turn && turnList.length > 0),
                guest: relayReady(),
                signInRequired: !relayReady(),
                modes: ['relay', 'direct']
            };
        }
        if (op === 'guest') return openGuest(address);
        if (op === 'ice') {
            return { iceServers: await buildIceServers(identify(body, request, address), address, relayModeOf(body)) };
        }
        if (op === 'host') {
            requireValue(rooms.size < maxRooms, 'Quick host capacity reached', 503);
            const name = validName(body.name);
            const color = validColor(body.color);
            const map = mapInfo(body.map);
            if (!map || map.id === 'random') throw new RequestError(400, 'Invalid duel map');
            const weapon = body.weapon === undefined ? 'vandal' : weaponInfo(body.weapon)?.id;
            if (!weapon || weapon === 'any' || weapon.startsWith('random-')) {
                throw new RequestError(400, 'Invalid duel weapon');
            }
            const hostFingerprint = normalizeFingerprint(body.fingerprint);
            const offer = validateSdp(body.offer, 'offer', hostFingerprint);
            const hostCandidates = validateCandidates(body.candidates);
            const hostAccount = identify(body, request, address);
            requireValue(!guestBusy(hostAccount), 'Guests can use one room at a time', 429);
            let active = 0;
            for (const room of rooms.values()) {
                if (room.address === address || (hostAccount && room.hostAccount === hostAccount)) ++active;
            }
            requireValue(active < 2, 'Close an existing Quick Host room first', 429);

            const invite = nextInvite();
            const hostTicket = randomBytes(24).toString('hex');
            rooms.set(invite, {
                invite,
                address,
                hostTicket,
                hostName: name,
                hostColor: color,
                hostAccount,
                hostFingerprint,
                relayOnly: relayModeOf(body),
                offer,
                hostCandidates,
                map: map.id,
                weapon,
                claimed: false,
                guestTicket: null,
                guestName: null,
                guestColor: 0,
                guestAccount: null,
                guestFingerprint: null,
                answer: null,
                guestCandidates: [],
                expiresAt: now() + inviteTtlMs
            });
            return {
                invite,
                hostTicket,
                expiresInMs: inviteTtlMs
            };
        }

        const invite = parseInvite(body.invite);
        const entry = rooms.get(invite);

        if (op === 'join') {
            const name = validName(body.name);
            const color = validColor(body.color);
            const guestFingerprint = body.fingerprint === undefined
                ? null : normalizeFingerprint(body.fingerprint);
            const guestAccount = identify(body, request, address);
            if (!entry || entry.expiresAt <= now()) {
                throw new RequestError(404, 'Quick invite invalid or expired');
            }
            if (entry.claimed) {
                throw new RequestError(409, 'Quick invite already used');
            }
            requireValue(!guestBusy(guestAccount), 'Guests can use one room at a time', 429);
            // Direct play needs both players to ask for it, and the host's choice is stored server side.
            if (relayModeOf(body) !== entry.relayOnly) {
                throw new RequestError(409, entry.relayOnly
                    ? 'This host only accepts relay connections'
                    : 'This host chose a direct connection, which needs your consent');
            }
            // Reserve the seat before awaiting the provider so simultaneous joins cannot both claim it.
            entry.claimed = true;
            let servers;
            try {
                servers = await buildIceServers(guestAccount, address, entry.relayOnly);
            } catch (failure) {
                entry.claimed = false;
                throw failure;
            }
            entry.expiresAt = now() + signalTtlMs;
            entry.guestTicket = randomBytes(24).toString('hex');
            entry.guestName = name;
            entry.guestColor = color;
            entry.guestAccount = guestAccount;
            entry.guestFingerprint = guestFingerprint;
            return {
                invite,
                guestTicket: entry.guestTicket,
                map: entry.map,
                weapon: entry.weapon,
                hostName: entry.hostName,
                hostColor: entry.hostColor,
                hostFingerprint: entry.hostFingerprint,
                relayOnly: entry.relayOnly,
                offer: entry.offer,
                candidates: entry.hostCandidates,
                iceServers: servers
            };
        }

        const ticket = body.ticket;
        if (typeof ticket !== 'string' || !ticketFormat.test(ticket)) {
            throw new RequestError(403, 'Invalid quick host ticket');
        }
        if (!entry || entry.expiresAt <= now()) {
            if (op === 'poll' || op === 'close') return { closed: true };
            throw new RequestError(404, 'Quick host session expired');
        }
        const isHost = ticket === entry.hostTicket;
        const isGuest = entry.claimed && ticket === entry.guestTicket;
        if (!isHost && !isGuest) {
            throw new RequestError(403, 'Unauthorized quick host ticket');
        }

        if (op === 'close') {
            rooms.delete(invite);
            const closer = isHost ? entry.hostAccount : entry.guestAccount;
            revokeFor(closer, isHost ? entry.address : address);
            if (String(closer).startsWith('guest:')) closeGuest(closer);
            return { ok: true, closed: true };
        }

        if (op === 'signal') {
            const incoming = validateCandidates(body.candidates);
            const target = isHost ? entry.hostCandidates : entry.guestCandidates;
            requireValue(target.length + incoming.length <= maxCandidates, 'Too many ICE candidates');
            requireValue(!isHost || body.answer === undefined, 'Only the guest can answer');
            if (isGuest && body.answer !== undefined) {
                if (entry.answer !== null) {
                    throw new RequestError(409, 'Answer already submitted');
                }
                const expectedFp = entry.guestFingerprint ?? normalizeFingerprint(body.fingerprint);
                entry.answer = validateSdp(body.answer, 'answer', expectedFp);
                entry.guestFingerprint = expectedFp;
            }
            target.push(...incoming);
            return { ok: true };
        }

        if (op === 'poll') {
            const cursor = body.cursor === undefined ? 0 : body.cursor;
            if (!Number.isSafeInteger(cursor) || cursor < 0) {
                throw new RequestError(400, 'Invalid candidate cursor');
            }
            if (isHost) {
                const candidates = entry.guestCandidates.slice(cursor);
                return {
                    closed: false,
                    claimed: entry.claimed,
                    ...(entry.claimed ? {
                        guestName: entry.guestName,
                        guestColor: entry.guestColor,
                        guestFingerprint: entry.guestFingerprint,
                        ...(entry.answer ? { answer: entry.answer } : {}),
                        candidates,
                        nextCursor: cursor + candidates.length
                    } : {})
                };
            }
            const candidates = entry.hostCandidates.slice(cursor);
            return {
                closed: false,
                candidates,
                nextCursor: cursor + candidates.length
            };
        }

        throw new RequestError(400, 'Unknown quick host operation');
    }

    return {
        handle,
        sweep,
        size: () => rooms.size
    };
}
