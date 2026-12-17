import { randomBytes, createHash } from 'node:crypto';
import { isIPv4 } from 'node:net';
import { mapInfo } from './catalog.mjs';
import { gameUdpVersion, leaseSeconds, supportedAgents } from './community.mjs';
import { queryGameStatus } from './game-status.mjs';
import { issueRoomToken, arenaRoomId } from './rooms.mjs';

export class RequestError extends Error {
    constructor(status, message) {
        super(message);
        this.status = status;
    }
}

export function requireValue(condition, message, status = 400) {
    if (!condition) throw new RequestError(status, message);
}

export const id = () => randomBytes(24).toString('hex');
export const hash = value => createHash('sha256').update(value).digest('hex');
export const bearer = request => /^Bearer ([!-~]{32,128})$/.exec(request.headers.authorization)?.[1];
const bounded = (value, low, high) => Number.isInteger(value) && value >= low && value <= high;

function settings(input, management = false) {
    const { name, port, map, capacity, abilities, allowedAgents, forceDefaultModel, visibility } = input ?? {};
    requireValue(typeof name === 'string' && name.trim() && Buffer.byteLength(name) <= 80 && !/\p{C}/u.test(name),
        'Enter a server name of 1 to 80 bytes');
    requireValue(bounded(port, 1024, 65535) && bounded(capacity, 2, 64), 'Invalid port or capacity');
    requireValue(map !== 'random' && mapInfo(map)?.id === map && typeof map === 'string', 'Unknown map');
    requireValue(typeof abilities === 'boolean' && typeof forceDefaultModel === 'boolean'
        && Array.isArray(allowedAgents) && allowedAgents.length <= supportedAgents.length
        && allowedAgents.every(agent => supportedAgents.includes(agent))
        && (!abilities || allowedAgents.length > 0)
        && new Set(allowedAgents).size === allowedAgents.length, 'Invalid agent policy');
    if (management) requireValue(['public', 'private'].includes(visibility), 'Invalid visibility');
    return { name, port, map, capacity, abilities, allowedAgents, forceDefaultModel,
        ...(management && { visibility }) };
}

export function directory({ now, nextCode, secret, arena, accounts, approvedHashes }) {
    const hosts = new Map();
    const listings = new Map();
    const sessions = new Map();
    const official = hash(secret);
    function remove(host) {
        listings.delete(host.room?.code);
        delete host.room;
        delete host.probe;
    }
    function sweep() {
        for (const [key, host] of hosts) {
            if (host.room?.until <= now()) remove(host);
            if (host.command?.until <= now()) {
                host.result = { ok: false, error: 'Command expired. Refresh and retry.' };
                delete host.command;
            }
            if (host.seen + 3600000 <= now()) hosts.delete(key);
        }
        for (const [key, session] of sessions) if (session.until <= now()) sessions.delete(key);
        accounts.sweep();
    }
    function lookup(code) {
        const room = listings.get(code);
        return room?.until > now() ? room : undefined;
    }
    function join(code) {
        const room = lookup(code);
        if (!room) return;
        requireValue(room.info.count < room.info.capacity, 'The arena is full', 409);
        return room.info;
    }
    function ticket(code, request) {
        const host = lookup(code);
        const account = accounts.identity(request);
        requireValue(sessions.size < 100000, 'Too many sessions', 503);
        const token = issueRoomToken({ secret: host?.secret ?? secret, room: arenaRoomId });
        const session = token.slice(32, 64);
        sessions.set(session, { owner: host?.owner ?? official, code, account, until: now() + 86400000 });
        return { token, session };
    }
    async function handle(body, request, dashboard) {
        const credential = bearer(request);
        requireValue(credential, 'Enter your host key', 401);
        const owner = hash(credential);
        const { op, code } = body;
        const peer = request.headers['x-real-ip'] ?? request.socket.remoteAddress;
        if (op === 'results' && !dashboard) {
            if (owner === official) {
                requireValue(code === 'ARENA2' && await arena(true), 'Official arena offline', 403);
            } else requireValue(lookup(code)?.owner === owner, 'Listing expired or unauthorized', 403);
            return accounts.record(body, owner, sessions);
        }
        requireValue(owner !== official, 'Use a dedicated community key', 403);
        let host = hosts.get(owner);
        if (!host && !dashboard && ['register', 'poll'].includes(op)) {
            requireValue(hosts.size < 4096, 'Host limit reached', 503);
            host = { seen: now() };
            hosts.set(owner, host);
        }
        requireValue(host, 'Manager unavailable. Check your key.', 404);
        if (code !== undefined) requireValue(host.room?.code === code && lookup(code),
            'Listing expired or unauthorized', 404);
        if (host.command?.until <= now()) sweep();
        if (dashboard) {
            if (op === 'command') {
                const { action, confirm } = body;
                requireValue(['start', 'stop', 'restart', 'configure'].includes(action), 'Unknown action');
                requireValue(confirm === true, 'Confirm the change');
                requireValue(!host.command && host.polled + 30000 > now(), 'Manager offline or busy', 409);
                const config = action === 'configure' ? settings(body.settings, true) : {};
                host.command = { id: id(), action, settings: config, until: now() + 60000 };
                delete host.result;
            } else requireValue(op === 'status', 'Unknown action');
            return { online: host.polled + 30000 > now(), running: host.running, settings: host.settings,
                room: lookup(host.room?.code)?.info, pending: host.command?.action, result: host.result };
        }
        host.seen = now();
        if (op === 'poll') {
            host.polled = now();
            if (typeof body.running === 'boolean') host.running = body.running;
            if (body.settings) host.settings = settings(body.settings, true);
            if (body.running === false || host.settings?.visibility === 'private') remove(host);
            return { commands: host.command ? [host.command] : [] };
        }
        if (op === 'ack') {
            requireValue(host.command && host.command.id === body.id && typeof body.ok === 'boolean',
                'Unknown or expired command', 409);
            if (body.ok && host.command.action === 'stop') {
                host.running = false;
                remove(host);
            }
            if (body.ok && ['start', 'restart'].includes(host.command.action)) host.running = true;
            if (body.ok && host.command.action === 'configure') {
                host.settings = host.command.settings;
                if (host.settings.visibility === 'private') remove(host);
            }
            host.result = body.ok ? { ok: true } :
                { ok: false, error: 'Operation failed. Check the manager console.' };
            delete host.command;
            return { ok: true };
        }
        if (op === 'withdraw') {
            remove(host);
            return { ok: true };
        }
        requireValue(op === 'register' || op === 'heartbeat', 'Unknown operation');
        requireValue(isIPv4(peer), 'An IPv4 game endpoint is required');
        requireValue(op === 'register' || code && lookup(code), 'Register again', 404);
        requireValue(body.visibility === undefined || body.visibility === 'public', 'Select public visibility');
        const config = settings(body);
        if (typeof body.sceneHash !== 'string' || !/^[a-f0-9]{64}$/.test(body.sceneHash)
            || approvedHashes?.[config.map] !== body.sceneHash) {
            remove(host);
            throw new RequestError(403, 'Install the approved map revision');
        }
        const count = body.count ?? (op === 'register' ? 0 : undefined);
        requireValue(bounded(count, 0, config.capacity) && (body.secondsLeft === undefined
            || bounded(body.secondsLeft, 0, 86400)), 'Invalid population or timer');
        if (body.gameUdpVersion !== gameUdpVersion) {
            remove(host);
            throw new RequestError(409, 'Update the game server');
        }
        const probe = host.probe = id();
        let status;
        try { status = JSON.parse(await queryGameStatus(peer, config.port)); } catch {}
        requireValue(host.probe === probe, 'Registration superseded', 409);
        if (status?.gameUdpVersion !== gameUdpVersion) {
            remove(host);
            throw new RequestError(409, 'Check the UDP port and game version');
        }
        const current = lookup(host.room?.code);
        requireValue(op === 'register' || current, 'Register again', 404);
        // A new registration replaces the old game instance and invalidates its participants.
        const roomCode = op === 'register' ? nextCode() : current.code;
        if (current) listings.delete(current.code);
        const info = { ...config, address: peer, code: roomCode, arena: true, count,
            secondsLeft: body.secondsLeft, gameUdpVersion, weapon: 'vandal',
            previousGameUdpVersion: status.previousGameUdpVersion === 'AV20' ? 'AV20' : undefined };
        host.room = { info, code: roomCode, owner, secret: credential, until: now() + leaseSeconds * 1000 };
        host.running = true;
        host.settings = { ...config, visibility: 'public' };
        listings.set(roomCode, host.room);
        return { code: roomCode, leaseSeconds };
    }
    return { sweep, join, ticket, handle, has: code => listings.has(code),
        list: () => [...listings.values()].filter(room => room.until > now()).map(room => room.info) };
}
