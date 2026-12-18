import { seasonBuddies } from './season.mjs';
import { createHash, randomBytes, timingSafeEqual } from 'node:crypto';
import { createServer } from 'node:http';
import { isIP } from 'node:net';
import { DatabaseSync } from 'node:sqlite';
import { createCatalog, creatorDownload, publicItem } from './catalog.mjs';
import { browseCatalog, browseDrill } from './browse.mjs';
import { encodeReplay, readReplay } from './replay.mjs';

const bodyLimit = 128 * 1024;
const docLimit = 100 * 1024;
const pageSize = 50;
const sessionDays = 30;
const publishPerDay = 10;
const rateWindowMs = 60_000;
const ratePerAddress = 120;
const shareFormat = /^[0-9a-f]{16}$/;
const statuses = new Set(['pending', 'approved', 'rejected', 'hidden']);

class RequestError extends Error {
    constructor(status, message) {
        super(message);
        this.status = status;
    }
}

function reply(response, status, body) {
    if (response.destroyed) return;
    response.writeHead(status, {
        'Content-Type': 'application/json; charset=utf-8',
        'Cache-Control': 'no-store',
        'X-Content-Type-Options': 'nosniff',
        ...(status === 413 ? { Connection: 'close' } : {})
    }).end(JSON.stringify(body));
}

function tokenHash(token) {
    return createHash('sha256').update(token).digest('hex');
}

function sameSecret(left, right) {
    const a = Buffer.from(String(left ?? ''));
    const b = Buffer.from(String(right ?? ''));
    return a.length === b.length && a.length > 0 && timingSafeEqual(a, b);
}

function text(value, minimum, maximum, { multiline = false } = {}) {
    if (typeof value !== 'string') return null;
    const trimmed = value.trim();
    if (trimmed.length < minimum || trimmed.length > maximum) return null;
    const control = multiline ? /[\u0000-\u0008\u000b\u000c\u000e-\u001f]/ : /[\u0000-\u001f\u007f]/;
    return control.test(trimmed) ? null : trimmed;
}

function finite(value, minimum, maximum) {
    return typeof value === 'number' && Number.isFinite(value) &&
        value >= minimum && value <= maximum;
}

async function readJson(request) {
    if (Number(request.headers['content-length']) > bodyLimit) {
        throw new RequestError(413, 'Request too large');
    }
    let size = 0;
    const chunks = [];
    for await (const chunk of request.iterator({ destroyOnReturn: false })) {
        size += chunk.length;
        if (size > bodyLimit) throw new RequestError(413, 'Request too large');
        chunks.push(chunk);
    }
    if (size === 0) throw new RequestError(400, 'Expected a JSON body');
    try {
        const body = JSON.parse(Buffer.concat(chunks).toString('utf8'));
        if (body && typeof body === 'object' && !Array.isArray(body)) return body;
    } catch {
        // Use the same response for invalid JSON and non-object bodies.
    }
    throw new RequestError(400, 'Expected a JSON object');
}

function iso(now) {
    return now().toISOString();
}

function pageNumber(params) {
    const value = params.get('page') ?? '1';
    const page = Number(value);
    if (!/^\d+$/.test(value) || page < 1 || !Number.isSafeInteger(page * pageSize)) {
        throw new RequestError(400, 'Expected a positive integer page');
    }
    return page;
}

function moderationItem(row) {
    return {
        shareCode: row.share_code,
        title: row.title,
        description: row.description,
        mapId: row.map_id,
        status: row.status,
        createdUtc: row.created_at,
        author: { name: row.author, uid: row.author_public }
    };
}

function leaderboardRow(row) {
    return {
        name: row.name,
        score: row.score,
        seconds: row.seconds,
        accuracy: row.accuracy,
        killed: row.killed,
        total: row.total,
        createdUtc: row.created_at
    };
}

export function createWorkshop({
    dbPath = ':memory:',
    seasonStart = '',
    maps = [],
    mapNames = {},
    discord = {},
    adminToken = '',
    exchange = null,
    fetchImpl = fetch,
    now = () => new Date(),
    maxCodesPerDay = publishPerDay,
    addressRate = ratePerAddress,
    newShareCode = () => randomBytes(8).toString('hex')
} = {}) {
    const seasonEpoch = seasonStart ? Date.parse(seasonStart) : null;
    if (seasonStart && (!Number.isFinite(seasonEpoch) || !/Z$/i.test(seasonStart))) {
        throw new Error('WORKSHOP_SEASON_START must be a UTC timestamp');
    }
    const seasonIndex = stamp => seasonEpoch === null ? -1 : Math.floor((stamp.getTime() - seasonEpoch) / 604800000);
    const database = new DatabaseSync(dbPath);
    database.exec(`
        PRAGMA journal_mode = WAL;
        PRAGMA foreign_keys = ON;
        CREATE TABLE IF NOT EXISTS users (
            discord_id TEXT PRIMARY KEY,
            public_id TEXT NOT NULL UNIQUE,
            name TEXT NOT NULL,
            created_at TEXT NOT NULL,
            banned_at TEXT
        );
        CREATE TABLE IF NOT EXISTS sessions (
            token_hash TEXT PRIMARY KEY,
            user_id TEXT NOT NULL REFERENCES users(discord_id),
            created_at TEXT NOT NULL,
            expires_at TEXT NOT NULL
        );
        CREATE TABLE IF NOT EXISTS drills (
            id INTEGER PRIMARY KEY,
            share_code TEXT NOT NULL UNIQUE,
            owner_id TEXT NOT NULL REFERENCES users(discord_id),
            title TEXT NOT NULL,
            description TEXT NOT NULL,
            map_id TEXT,
            doc_json TEXT NOT NULL,
            doc_sha256 TEXT NOT NULL,
            status TEXT NOT NULL,
            ranked INTEGER NOT NULL DEFAULT 0,
            created_at TEXT NOT NULL,
            updated_at TEXT NOT NULL,
            moderator_id TEXT,
            moderation_note TEXT
        );
        CREATE INDEX IF NOT EXISTS drills_public ON drills(status, updated_at DESC);
        CREATE INDEX IF NOT EXISTS drills_owner ON drills(owner_id, created_at);
        CREATE TABLE IF NOT EXISTS likes (
            user_id TEXT NOT NULL REFERENCES users(discord_id),
            drill_id INTEGER NOT NULL REFERENCES drills(id),
            created_at TEXT NOT NULL,
            PRIMARY KEY (user_id, drill_id)
        );
        CREATE INDEX IF NOT EXISTS likes_drill ON likes(drill_id);
        CREATE TABLE IF NOT EXISTS scores (
            id INTEGER PRIMARY KEY,
            drill_id INTEGER NOT NULL REFERENCES drills(id),
            user_id TEXT NOT NULL REFERENCES users(discord_id),
            score REAL NOT NULL,
            seconds REAL NOT NULL,
            accuracy REAL NOT NULL,
            killed INTEGER NOT NULL,
            total INTEGER NOT NULL,
            created_at TEXT NOT NULL,
            UNIQUE (drill_id, user_id)
        );
        CREATE INDEX IF NOT EXISTS scores_board ON scores(drill_id, score DESC, seconds ASC);
        CREATE TABLE IF NOT EXISTS rolling_scores (
            id INTEGER PRIMARY KEY,
            drill_id INTEGER NOT NULL REFERENCES drills(id),
            user_id TEXT NOT NULL REFERENCES users(discord_id),
            score REAL NOT NULL, seconds REAL NOT NULL, accuracy REAL NOT NULL,
            killed INTEGER NOT NULL, total INTEGER NOT NULL, created_at TEXT NOT NULL,
            UNIQUE (drill_id, user_id)
        );
        CREATE TABLE IF NOT EXISTS season_scores (
            id INTEGER PRIMARY KEY, season INTEGER NOT NULL,
            drill_id INTEGER NOT NULL REFERENCES drills(id), user_id TEXT NOT NULL REFERENCES users(discord_id),
            score REAL NOT NULL, seconds REAL NOT NULL, created_at TEXT NOT NULL,
            UNIQUE(season, drill_id, user_id)
        );
        CREATE INDEX IF NOT EXISTS rolling_scores_board ON rolling_scores(drill_id, score DESC, seconds ASC);
    `);
    if (!database.prepare('PRAGMA table_info(drills)').all().some(column => column.name === 'ranked')) {
        database.exec('ALTER TABLE drills ADD COLUMN ranked INTEGER NOT NULL DEFAULT 0');
    }
    if (!database.prepare('PRAGMA table_info(users)').all().some(column => column.name === 'coach')) {
        database.exec('ALTER TABLE users ADD COLUMN coach INTEGER NOT NULL DEFAULT 0');
    }
    if (!database.prepare('PRAGMA table_info(scores)').all().some(column => column.name === 'last_played')) {
        database.exec('ALTER TABLE scores ADD COLUMN last_played TEXT');
    }
    for (const column of ['run_ticket', 'run']) {
        if (!database.prepare('PRAGMA table_info(rolling_scores)').all().some(entry => entry.name === column)) {
            database.exec(`ALTER TABLE rolling_scores ADD COLUMN ${column} TEXT`);
        }
    }

    const allowedMaps = new Set(maps);
    const addresses = new Map();
    const catalog = createCatalog(database, now);

    const statements = {
        user: database.prepare(
            'SELECT discord_id, public_id, name, banned_at FROM users WHERE discord_id = ?'),
        addUser: database.prepare(
            'INSERT INTO users(discord_id, public_id, name, created_at) VALUES(?, ?, ?, ?) ' +
            'ON CONFLICT(discord_id) DO UPDATE SET name = excluded.name'),
        session: database.prepare(
            'SELECT s.user_id, s.expires_at, u.name, u.public_id, u.banned_at FROM sessions s ' +
            'JOIN users u ON u.discord_id = s.user_id WHERE s.token_hash = ?'),
        addSession: database.prepare(
            'INSERT INTO sessions(token_hash, user_id, created_at, expires_at) VALUES(?, ?, ?, ?)'),
        dropSession: database.prepare('DELETE FROM sessions WHERE token_hash = ?'),
        cleanSessions: database.prepare('DELETE FROM sessions WHERE expires_at < ?'),
        recentUploads: database.prepare(
            'SELECT COUNT(*) AS count FROM drills WHERE owner_id = ? AND created_at > ?'),
        codeTaken: database.prepare('SELECT 1 FROM drills WHERE share_code = ?'),
        insertDrill: database.prepare(
            'INSERT INTO drills(share_code, owner_id, title, description, map_id, doc_json, ' +
            'doc_sha256, status, created_at, updated_at) VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?, ?)'),
        drillByCode: database.prepare(
            'SELECT d.*, u.name AS author, u.public_id AS author_public, u.coach FROM drills d ' +
            'JOIN users u ON u.discord_id = d.owner_id WHERE d.share_code = ?'),
        pendingCount: database.prepare(
            "SELECT COUNT(*) AS count FROM drills WHERE status = 'pending'"),
        pendingPage: database.prepare(
            "SELECT d.share_code, d.title, d.description, d.map_id, d.status, d.created_at, " +
            "u.name AS author, u.public_id AS author_public FROM drills d " +
            "JOIN users u ON u.discord_id = d.owner_id WHERE d.status = 'pending' " +
            "ORDER BY d.created_at ASC, d.id ASC LIMIT ? OFFSET ?"),
        userByPublic: database.prepare(
            'SELECT discord_id, public_id, name, banned_at FROM users WHERE public_id = ?'),
        setBan: database.prepare('UPDATE users SET banned_at = ? WHERE public_id = ?'),
        likeCount: database.prepare('SELECT COUNT(*) AS count FROM likes WHERE drill_id = ?'),
        liked: database.prepare('SELECT 1 FROM likes WHERE drill_id = ? AND user_id = ?'),
        addLike: database.prepare('INSERT OR IGNORE INTO likes(user_id, drill_id, created_at) VALUES(?, ?, ?)'),
        dropLike: database.prepare('DELETE FROM likes WHERE user_id = ? AND drill_id = ?'),
        moderate: database.prepare(
            'UPDATE drills SET status = ?, moderator_id = ?, moderation_note = ?, updated_at = ? ' +
            'WHERE share_code = ?'),
        setRanked: database.prepare('UPDATE drills SET ranked = ? WHERE share_code = ?'),
        setCoach: database.prepare('UPDATE users SET coach = ? WHERE discord_id = (SELECT owner_id FROM drills WHERE share_code = ?)'),
        scoreUpsert: database.prepare(
            'INSERT INTO scores(drill_id, user_id, score, seconds, accuracy, killed, total, created_at) ' +
            'VALUES(?, ?, ?, ?, ?, ?, ?, ?) ON CONFLICT(drill_id, user_id) DO UPDATE SET ' +
            'score = excluded.score, seconds = excluded.seconds, accuracy = excluded.accuracy, ' +
            'killed = excluded.killed, total = excluded.total, created_at = excluded.created_at ' +
            'WHERE excluded.score > scores.score OR (excluded.score = scores.score AND ' +
            'excluded.seconds < scores.seconds)'),
        rollingUpsert: database.prepare(
            'INSERT INTO rolling_scores(drill_id, user_id, score, seconds, accuracy, killed, total, created_at) ' +
            'VALUES(?, ?, ?, ?, ?, ?, ?, ?) ON CONFLICT(drill_id, user_id) DO UPDATE SET ' +
            'score = excluded.score, seconds = excluded.seconds, accuracy = excluded.accuracy, ' +
            'killed = excluded.killed, total = excluded.total, created_at = excluded.created_at ' +
            'WHERE rolling_scores.created_at <= ? OR excluded.score > rolling_scores.score OR ' +
            '(excluded.score = rolling_scores.score AND excluded.seconds < rolling_scores.seconds)'),
        seasonUpsert: database.prepare(
            'INSERT INTO season_scores(season, drill_id, user_id, score, seconds, created_at) VALUES(?, ?, ?, ?, ?, ?) ' +
            'ON CONFLICT(season, drill_id, user_id) DO UPDATE SET score=excluded.score, seconds=excluded.seconds, created_at=excluded.created_at ' +
            'WHERE excluded.score > season_scores.score OR (excluded.score = season_scores.score AND excluded.seconds < season_scores.seconds)'),
        seasonBest: database.prepare('SELECT score, seconds FROM season_scores WHERE season = ? AND drill_id = ? AND user_id = ?'),
        seasonPlaces: database.prepare(
            'WITH ranked AS (SELECT season, user_id, ROW_NUMBER() OVER (PARTITION BY season, drill_id ' +
            'ORDER BY score DESC, seconds ASC, created_at ASC, id ASC) AS place, ' +
            'COUNT(*) OVER (PARTITION BY season, drill_id) AS players FROM season_scores WHERE season <= ?) ' +
            'SELECT season, place, players FROM ranked WHERE user_id = ? ORDER BY season, place, players DESC'),
        seasonBoard: database.prepare(
            'WITH ranked AS (SELECT s.user_id, u.name, s.score, s.seconds, s.created_at, ' +
            'ROW_NUMBER() OVER (ORDER BY s.score DESC, s.seconds ASC, s.created_at ASC, s.id ASC) AS rank, ' +
            'COUNT(*) OVER () AS playerCount FROM season_scores s JOIN users u ON u.discord_id = s.user_id ' +
            'WHERE s.season = ? AND s.drill_id = ?) ' +
            'SELECT * FROM ranked WHERE rank <= ? OR user_id = ? ORDER BY rank'),
        rollingBest: database.prepare(
            'SELECT s.score, s.seconds, s.accuracy, s.killed, s.total, s.created_at, u.name ' +
            'FROM rolling_scores s JOIN users u ON u.discord_id = s.user_id WHERE s.drill_id = ? AND s.user_id = ?'),
        rolling: database.prepare(
            'WITH ranked AS (SELECT s.user_id, s.score, s.seconds, s.accuracy, s.killed, s.total, s.created_at, (s.run IS NOT NULL AND u.banned_at IS NULL) AS has_run, u.name, ' +
            'ROW_NUMBER() OVER (ORDER BY s.score DESC, s.seconds ASC, s.created_at ASC, s.id ASC) AS rank, ' +
            'COUNT(*) OVER () AS playerCount FROM rolling_scores s JOIN users u ON u.discord_id = s.user_id ' +
            'WHERE s.drill_id = ? AND s.created_at > ?) ' +
            'SELECT * FROM ranked WHERE rank <= ? OR user_id = ? ORDER BY rank'),
        rollingRun: database.prepare('SELECT s.run FROM rolling_scores s JOIN users u ON u.discord_id = s.user_id WHERE s.drill_id = ? AND s.user_id = ? AND u.banned_at IS NULL'),
        boards: database.prepare(
            'WITH ranked AS (SELECT d.share_code, s.user_id, s.score, s.seconds, s.accuracy, s.killed, s.total, s.created_at, u.name, ' +
            'ROW_NUMBER() OVER (PARTITION BY d.id ORDER BY s.score DESC, s.seconds ASC, s.created_at ASC, s.id ASC) AS rank, ' +
            'COUNT(*) OVER (PARTITION BY d.id) AS playerCount FROM rolling_scores s ' +
            "JOIN drills d ON d.id = s.drill_id AND d.status = 'approved' JOIN users u ON u.discord_id = s.user_id " +
            'WHERE s.created_at > ?) SELECT * FROM ranked WHERE rank = 1 OR user_id = ?'),
        top: database.prepare(
            'SELECT s.score, s.seconds, s.accuracy, s.killed, s.total, s.created_at, u.name ' +
            'FROM scores s JOIN users u ON u.discord_id = s.user_id WHERE s.drill_id = ? ' +
            'ORDER BY s.score DESC, s.seconds ASC, s.created_at ASC LIMIT 5'),
        best: database.prepare(
            'SELECT s.score, s.seconds, s.accuracy, s.killed, s.total, s.created_at, u.name ' +
            'FROM scores s JOIN users u ON u.discord_id = s.user_id ' +
            'WHERE s.drill_id = ? AND s.user_id = ?')
    };

    function user(request) {
        const header = request.headers.authorization;
        if (typeof header !== 'string' || !header.startsWith('Bearer ')) return null;
        const token = header.slice(7).trim();
        if (token.length < 32 || token.length > 256) return null;
        const row = statements.session.get(tokenHash(token));
        if (!row) return null;
        if (new Date(row.expires_at).getTime() <= now().getTime()) return null;
        return { id: row.user_id, name: row.name, publicId: row.public_id,
            banned: Boolean(row.banned_at) };
    }

    function issue(userId, name) {
        const token = randomBytes(32).toString('hex');
        const createdAt = iso(now);
        const expires = new Date(now().getTime() + sessionDays * 86_400_000).toISOString();
        statements.addSession.run(tokenHash(token), userId, createdAt, expires);
        return { token, user: { id: userId, name }, expiresUtc: expires };
    }

    function admin(request) {
        return adminToken.length > 0 &&
            sameSecret(request.headers['x-workshop-admin'], adminToken);
    }

    function clientAddress(request) {
        const socket = request.socket.remoteAddress;
        const loopback = socket === '127.0.0.1' || socket === '::1' ||
            socket === '::ffff:127.0.0.1';
        if (loopback) {
            const real = request.headers['x-real-ip'];
            if (typeof real === 'string' && isIP(real)) return real;
            const forwarded = request.headers['x-forwarded-for'];
            if (typeof forwarded === 'string') {
                const first = forwarded.split(',')[0].trim();
                if (isIP(first)) return first;
            }
        }
        return socket ?? 'local';
    }

    function limited(request) {
        const key = clientAddress(request);
        const stamp = now().getTime();
        const window = addresses.get(key);
        if (!window || stamp - window.start >= rateWindowMs) {
            if (addresses.size > 4096) {
                for (const [address, entry] of addresses) {
                    if (stamp - entry.start >= rateWindowMs) addresses.delete(address);
                }
                if (addresses.size > 4096) addresses.clear();
            }
            addresses.set(key, { start: stamp, count: 1 });
            return false;
        }
        window.count += 1;
        return window.count > addressRate;
    }

    function countLikes(drillId) {
        return statements.likeCount.get(drillId).count;
    }

    function visible(code, includePending = false) {
        const row = statements.drillByCode.get(code);
        if (!row) return null;
        if (!includePending && row.status !== 'approved') return null;
        return row;
    }

    function validateDoc(doc) {
        if (!doc || typeof doc !== 'object' || Array.isArray(doc)) {
            throw new RequestError(400, 'Drill document must be an object');
        }
        if (doc.schemaVersion !== 2) {
            throw new RequestError(400, 'Drill document must use schemaVersion 2');
        }
        const encoded = JSON.stringify(doc);
        if (Buffer.byteLength(encoded) > docLimit) {
            throw new RequestError(413, 'Drill document is too large');
        }
        const map = doc.environment?.map;
        if (map != null && (typeof map !== 'string' || !allowedMaps.has(map))) {
            throw new RequestError(400, 'Unknown map in the drill document');
        }
        return { encoded, hash: createHash('sha256').update(encoded).digest('hex') };
    }

    async function api(request, response, url) {
        const segments = url.pathname.split('/').filter(Boolean);
        if (request.method === 'GET' && url.pathname === '/v1/boards') {
            const account = user(request);
            const cutoff = new Date(now().getTime() - 14 * 86_400_000).toISOString();
            const boards = {};
            const mine = {};
            for (const row of statements.boards.all(cutoff, account?.id ?? null)) {
                if (row.rank === 1) boards[row.share_code] = { players: row.playerCount, leader: leaderboardRow(row) };
                if (account && row.user_id === account.id) mine[row.share_code] = { ...leaderboardRow(row), rank: row.rank };
            }
            return reply(response, 200, { boards, mine, days: 14 });
        }
        if (request.method === 'GET' && url.pathname === '/v1/health') {
            return reply(response, 200, {
                ok: true, service: 'aimval-workshop', formatVersion: 1,
                discordConfigured: Boolean(discord.clientId && discord.clientSecret)
            });
        }
        if (request.method === 'GET' && url.pathname === '/v1/auth/discord/url') {
            if (!discord.clientId || !discord.redirectUri) {
                throw new RequestError(503, 'Discord sign in is not configured');
            }
            const state = text(url.searchParams.get('state'), 16, 128);
            const challenge = text(url.searchParams.get('challenge'), 43, 128);
            if (!state || !challenge) throw new RequestError(400, 'Invalid sign in request');
            const parameters = new URLSearchParams({
                client_id: discord.clientId,
                redirect_uri: discord.redirectUri,
                response_type: 'code',
                scope: 'identify',
                state,
                code_challenge: challenge,
                code_challenge_method: 'S256'
            });
            return reply(response, 200, {
                url: `https://discord.com/oauth2/authorize?${parameters}`
            });
        }
        if (request.method === 'POST' && url.pathname === '/v1/auth/discord/exchange') {
            if (!exchange) throw new RequestError(503, 'Discord sign in is not configured');
            const body = await readJson(request);
            const code = text(body.code, 4, 512);
            const verifier = text(body.verifier, 43, 128);
            if (!code || !verifier) throw new RequestError(400, 'Invalid sign in code');
            const account = await exchange({ code, verifier, redirectUri: discord.redirectUri });
            if (!account || typeof account.id !== 'string' ||
                typeof account.name !== 'string' || !text(account.name, 1, 80)) {
                throw new RequestError(502, 'Discord sign in failed');
            }
            statements.addUser.run(account.id, randomBytes(8).toString('hex'),
                String(account.name).slice(0, 80), iso(now));
            const row = statements.user.get(account.id);
            if (row?.banned_at) throw new RequestError(403, 'This account is banned');
            return reply(response, 200, issue(account.id, row.name));
        }
        if (request.method === 'GET' && url.pathname === '/v1/auth/session') {
            const account = user(request);
            if (!account) throw new RequestError(401, 'Sign in required');
            if (account.banned) throw new RequestError(403, 'This account is banned');
            const result = { user: { id: account.id, name: account.name } };
            const index = Math.max(-1, seasonIndex(now()));
            if (seasonEpoch !== null) {
                const places = statements.seasonPlaces.all(index, account.id);
                const current = places.find(entry => entry.season === index);
                result.user.season = { index, startsAt: new Date(seasonEpoch + Math.max(0, index) * 604800000).toISOString(),
                    endsAt: new Date(seasonEpoch + (index + 1) * 604800000).toISOString(), minPlayers: 30,
                    best: current ? { place: current.place, players: current.players } : null };
                result.user.buddies = [];
                for (const entry of places.filter(entry => entry.season < index)) {
                    for (const id of seasonBuddies({ ranked: true, playerCount: entry.players, place: entry.place })) {
                        if (!result.user.buddies.some(buddy => buddy.id === id)) {
                            result.user.buddies.push({ id, place: entry.place, season: entry.season });
                        }
                    }
                }
            }
            return reply(response, 200, result);
        }
        if (request.method === 'POST' && url.pathname === '/v1/auth/logout') {
            const header = request.headers.authorization;
            if (typeof header === 'string' && header.startsWith('Bearer ')) {
                statements.dropSession.run(tokenHash(header.slice(7).trim()));
            }
            return reply(response, 200, { ok: true });
        }
        if (request.method === 'GET' && (url.pathname === '/v1/workshop' || url.pathname === '/browse')) {
            const page = pageNumber(url.searchParams);
            const q = text(url.searchParams.get('q') ?? '', 0, 128);
            const map = text(url.searchParams.get('map') ?? '', 0, 32);
            const sort = url.searchParams.get('sort') ?? 'newest';
            if (q === null || map === null || (sort !== 'newest' && sort !== 'popular' && sort !== 'weekly')) {
                throw new RequestError(400, 'Invalid workshop filters');
            }
            const filters = { q, map, sort, page };
            if (url.searchParams.get('ranked') === '1') filters.ranked = '1';
            if (url.pathname === '/browse' && url.searchParams.has('drill')) {
                const row = visible(url.searchParams.get('drill'));
                const file = row && creatorDownload(row, { doc: JSON.parse(row.doc_json) });
                return browseDrill(response, row, file, filters, mapNames);
            }
            const results = catalog({ ...filters, pageSize, userId: user(request)?.id ?? null });
            if (url.pathname === '/browse') {
                return browseCatalog(response, results, filters, allowedMaps, mapNames);
            }
            return reply(response, 200, results);
        }
        if (segments[0] === 'v1' && segments[1] === 'scenes' && segments.length === 3 &&
            request.method === 'GET') {
            const row = visible(segments[2]);
            if (!row) throw new RequestError(404, 'Drill not found');
            const doc = JSON.parse(row.doc_json);
            const scene = {
                authorNickname: row.author,
                authorUid: row.author_public,
                blockCount: Array.isArray(doc.blocks) ? doc.blocks.length : 0,
                doc
            };
            if (url.searchParams.get('format') === 'drill') {
                const file = creatorDownload(row, scene);
                if (!file) throw new RequestError(422, 'Incomplete Creator document');
                response.setHeader('Content-Disposition', `attachment; filename="${file.item.sceneKey}.json"`);
                return reply(response, 200, file);
            }
            return reply(response, 200, { item: publicItem(row, countLikes(row.id)), scene });
        }
        if (request.method === 'POST' && url.pathname === '/v1/workshop') {
            const account = user(request);
            if (!account) throw new RequestError(401, 'Sign in with Discord to publish');
            if (account.banned) throw new RequestError(403, 'This account is banned');
            const body = await readJson(request);
            const title = text(body.title, 1, 80);
            const description = text(body.description ?? '', 0, 500, { multiline: true });
            const mapId = body.mapId == null ? null : text(body.mapId, 1, 32);
            if (!title || description === null || (body.mapId != null && !allowedMaps.has(mapId))) {
                throw new RequestError(400, 'Invalid drill details');
            }
            const { encoded, hash } = validateDoc(body.doc);
            const docMap = typeof body.doc.environment?.map === 'string'
                ? body.doc.environment.map : null;
            if (mapId !== docMap) {
                throw new RequestError(400, 'mapId must match the drill document map');
            }
            if (body.shareCode !== undefined) {
                throw new RequestError(400, 'Share codes are assigned by the server');
            }
            const day = new Date(now().getTime() - 86_400_000).toISOString();
            if (statements.recentUploads.get(account.id, day).count >= maxCodesPerDay) {
                throw new RequestError(429, 'Daily publish limit reached');
            }
            let code = '';
            // Draw a fresh server-side code until an unused one is found. A repeated random
            // value or a stale call cannot squat an existing or upstream code.
            for (let attempt = 0; attempt < 32 && !code; ++attempt) {
                const candidate = String(newShareCode());
                if (shareFormat.test(candidate) && !statements.codeTaken.get(candidate)) {
                    code = candidate;
                }
            }
            if (!code) throw new RequestError(503, 'Could not assign a share code');
            const stamp = iso(now);
            statements.insertDrill.run(code, account.id, title, description, mapId, encoded, hash,
                'pending', stamp, stamp);
            return reply(response, 201, { shareCode: code, status: 'pending' });
        }
        if (segments[0] === 'v1' && segments[1] === 'workshop' && segments.length === 4 &&
            segments[3] === 'like') {
            const row = visible(segments[2]);
            if (!row) throw new RequestError(404, 'Drill not found');
            if (request.method === 'GET') {
                const account = user(request);
                return reply(response, 200, {
                    likes: countLikes(row.id),
                    liked: account ? Boolean(statements.liked.get(row.id, account.id)) : false
                });
            }
            const account = user(request);
            if (!account) throw new RequestError(401, 'Sign in with Discord to like a drill');
            if (account.banned) throw new RequestError(403, 'This account is banned');
            if (request.method === 'PUT') {
                statements.addLike.run(account.id, row.id, iso(now));
            } else if (request.method === 'DELETE') {
                statements.dropLike.run(account.id, row.id);
            } else {
                throw new RequestError(405, 'Use PUT or DELETE');
            }
            return reply(response, 200, {
                likes: countLikes(row.id),
                liked: request.method === 'PUT'
            });
        }
        if (segments[0] === 'v1' && segments[1] === 'workshop' && segments.length === 4 &&
            segments[3] === 'run') {
            const row = visible(segments[2]);
            if (!row || !row.ranked) throw new RequestError(404, 'Drill not found');
            const top = () => statements.rolling.all(row.id, new Date(now().getTime() - 14 * 86_400_000).toISOString(), 10, null);
            if (request.method === 'GET') {
                const place = url.searchParams.get('place');
                if (!/^(?:[1-9]|10)$/.test(place ?? '')) throw new RequestError(400, 'Invalid place');
                const entry = top().find(item => item.rank === Number(place));
                if (!entry?.has_run) throw new RequestError(404, 'Run not found');
                const run = statements.rollingRun.get(row.id, entry.user_id)?.run;
                if (!run) throw new RequestError(404, 'Run not found');
                return reply(response, 200, { gz: run });
            }
            if (request.method !== 'POST') throw new RequestError(405, 'Use GET or POST');
            const account = user(request);
            if (!account) throw new RequestError(401, 'Sign in required');
            if (account.banned) throw new RequestError(403, 'This account is banned');
            const ticket = request.headers['x-run-ticket'];
            const eligible = () => top().some(entry => entry.user_id === account.id);
            const stored = () => database.prepare('SELECT run_ticket FROM rolling_scores WHERE drill_id = ? AND user_id = ?').get(row.id, account.id)?.run_ticket;
            if (!eligible() || !sameSecret(ticket, stored())) throw new RequestError(403, 'Invalid run ticket');
            let recording;
            try { recording = await readReplay(request); } catch (error) {
                throw new RequestError(error.statusCode === 413 ? 413 : 400, error.message);
            }
            const current = user(request);
            if (!current || current.id !== account.id || current.banned || !visible(segments[2])?.ranked ||
                !eligible() || !sameSecret(ticket, stored())) throw new RequestError(403, 'Invalid run ticket');
            let gz;
            try { gz = encodeReplay(recording); } catch (error) {
                if (error.statusCode === 413) throw new RequestError(413, error.message);
                throw error;
            }
            database.prepare('UPDATE rolling_scores SET run = ?, run_ticket = NULL WHERE drill_id = ? AND user_id = ?').run(gz, row.id, account.id);
            return reply(response, 200, { kept: true });
        }
        if (segments[0] === 'v1' && segments[1] === 'workshop' && segments.length === 4 &&
            segments[3] === 'scores') {
            const row = visible(segments[2]);
            if (!row) throw new RequestError(404, 'Drill not found');
            if (request.method === 'GET') {
                const account = user(request);
                if (url.searchParams.get('period') === 'rolling') {
                    const rawLimit = url.searchParams.get('limit') ?? '5';
                    if (!/^(?:[5-9]|[1-9][0-9]|100)$/.test(rawLimit)) {
                        throw new RequestError(400, 'Invalid limit');
                    }
                    const cutoff = new Date(now().getTime() - 14 * 86_400_000).toISOString();
                    const rows = statements.rolling.all(row.id, cutoff, Number(rawLimit), account?.id ?? null);
                    const best = account && rows.find(entry => entry.user_id === account.id);
                    const result = {
                        top: rows.filter(entry => entry.rank <= Number(rawLimit)).map(entry => ({ ...leaderboardRow(entry), rank: entry.rank, ...(row.ranked && entry.rank <= 10 ? { run: Boolean(entry.has_run) } : {}) })),
                        playerCount: rows[0]?.playerCount ?? 0,
                        best: best ? { ...leaderboardRow(best), rank: best.rank } : null
                    };
                    const index = seasonIndex(now());
                    if (index >= 0 && row.status === 'approved' && row.ranked) {
                        const seasonRows = statements.seasonBoard.all(index, row.id, Number(rawLimit), account?.id ?? null);
                        const seasonRow = entry => ({ name: entry.name, rank: entry.rank, score: entry.score,
                            seconds: entry.seconds, createdUtc: entry.created_at });
                        const own = account && seasonRows.find(entry => entry.user_id === account.id);
                        result.season = { index, endsAt: new Date(seasonEpoch + (index + 1) * 604800000).toISOString(),
                            minPlayers: 30, playerCount: seasonRows[0]?.playerCount ?? 0,
                            top: seasonRows.filter(entry => entry.rank <= Number(rawLimit)).map(seasonRow),
                            best: own ? seasonRow(own) : null };
                    }
                    return reply(response, 200, result);
                }
                const best = account ? statements.best.get(row.id, account.id) : undefined;
                return reply(response, 200, {
                    top: statements.top.all(row.id).map(leaderboardRow),
                    best: best ? leaderboardRow(best) : null
                });
            }
            if (request.method !== 'POST') throw new RequestError(405, 'Use GET or POST');
            const account = user(request);
            if (!account) throw new RequestError(401, 'Sign in with Discord to submit a score');
            if (account.banned) throw new RequestError(403, 'This account is banned');
            const body = await readJson(request);
            const score = body.score;
            const seconds = body.seconds;
            const accuracy = body.accuracy;
            const killed = body.killed;
            const total = body.total;
            if (!finite(score, 0, 1e9) || !finite(seconds, 0, 86_400) ||
                !finite(accuracy, 0, 1) || !Number.isInteger(killed) || killed < 0 ||
                killed > 1e6 || !Number.isInteger(total) || total < killed || total > 1e6) {
                throw new RequestError(400, 'Invalid score');
            }
            const stamp = now();
            let runTicket;
            database.exec('BEGIN');
            try {
                statements.scoreUpsert.run(row.id, account.id, score, seconds, accuracy, killed,
                    total, stamp.toISOString());
                database.prepare('UPDATE scores SET last_played = ? WHERE drill_id = ? AND user_id = ?')
                    .run(stamp.toISOString(), row.id, account.id);
                const changed = statements.rollingUpsert.run(row.id, account.id, Math.round(score), Math.round(seconds * 100) / 100,
                    accuracy, killed, total, stamp.toISOString(),
                    new Date(stamp.getTime() - 14 * 86_400_000).toISOString());
                if (changed.changes) {
                    database.prepare('UPDATE rolling_scores SET run = NULL, run_ticket = NULL WHERE drill_id = ? AND user_id = ?').run(row.id, account.id);
                    const current = user(request);
                    if (current?.id === account.id && !current.banned && visible(segments[2])?.ranked && statements.rolling.all(row.id, new Date(stamp.getTime() - 14 * 86_400_000).toISOString(), 10, null).some(entry => entry.user_id === account.id)) {
                        runTicket = randomBytes(32).toString('hex');
                        database.prepare('UPDATE rolling_scores SET run_ticket = ? WHERE drill_id = ? AND user_id = ?').run(runTicket, row.id, account.id);
                    }
                }
                const index = seasonIndex(stamp);
                if (index >= 0 && row.status === 'approved' && row.ranked) {
                    statements.seasonUpsert.run(index, row.id, account.id, Math.round(score),
                        Math.round(seconds * 100) / 100, stamp.toISOString());
                }
                database.exec('COMMIT');
            } catch (error) {
                database.exec('ROLLBACK');
                throw error;
            }
            return reply(response, 200, {
                best: leaderboardRow(statements.best.get(row.id, account.id)),
                top: statements.top.all(row.id).map(leaderboardRow),
                rollingBest: leaderboardRow(statements.rollingBest.get(row.id, account.id)),
                serverUtc: stamp.toISOString(),
                ...(runTicket ? { runTicket } : {}),
                ...(seasonEpoch === null ? {} : {
                    seasonBest: seasonIndex(stamp) >= 0 && row.status === 'approved' && row.ranked
                        ? statements.seasonBest.get(seasonIndex(stamp), row.id, account.id) ?? null : null,
                    seasonEndsUtc: new Date(seasonEpoch + Math.max(0, seasonIndex(stamp) + 1) * 604800000).toISOString()
                })
            });
        }
        if (request.method === 'GET' && segments[0] === 'v1' &&
            segments[1] === 'moderation' && segments[2] === 'pending' &&
            segments.length === 3) {
            if (!admin(request)) throw new RequestError(403, 'Moderator token required');
            const page = pageNumber(url.searchParams);
            const total = statements.pendingCount.get().count;
            const rows = statements.pendingPage.all(pageSize, (page - 1) * pageSize);
            return reply(response, 200, {
                page,
                pageSize,
                total,
                items: rows.map(moderationItem)
            });
        }
        if (segments[0] === 'v1' && segments[1] === 'moderation' &&
            segments[2] === 'users' && segments.length === 5) {
            if (!admin(request)) throw new RequestError(403, 'Moderator token required');
            if (request.method !== 'POST') throw new RequestError(405, 'Use POST');
            const action = segments[4];
            if (action !== 'ban' && action !== 'unban') {
                throw new RequestError(404, 'Not found');
            }
            const row = statements.userByPublic.get(segments[3]);
            if (!row) throw new RequestError(404, 'Account not found');
            const banned = action === 'ban';
            statements.setBan.run(banned ? iso(now) : null, row.public_id);
            return reply(response, 200, { publicId: row.public_id, banned });
        }
        if (request.method === 'POST' && segments[0] === 'v1' && segments[1] === 'moderation' &&
            segments.length === 3) {
            if (!admin(request)) throw new RequestError(403, 'Moderator token required');
            const body = await readJson(request);
            if (body.action === 'coach' || body.action === 'uncoach') {
                const coach = body.action === 'coach';
                const result = statements.setCoach.run(Number(coach), segments[2]);
                if (result.changes === 0) throw new RequestError(404, 'Drill not found');
                return reply(response, 200, { shareCode: segments[2], coach });
            }
            if (body.action === 'rank' || body.action === 'unrank') {
                const ranked = body.action === 'rank';
                const result = statements.setRanked.run(Number(ranked), segments[2]);
                if (result.changes === 0) throw new RequestError(404, 'Drill not found');
                return reply(response, 200, { shareCode: segments[2], ranked });
            }
            if (!statuses.has(body.status) || body.status === 'pending') {
                throw new RequestError(400, 'Invalid moderation status');
            }
            const note = text(body.note ?? '', 0, 200, { multiline: false });
            if (note === null) throw new RequestError(400, 'Invalid moderation note');
            const result = statements.moderate.run(body.status, 'moderator', note, iso(now),
                segments[2]);
            if (result.changes === 0) throw new RequestError(404, 'Drill not found');
            return reply(response, 200, { shareCode: segments[2], status: body.status });
        }
        throw new RequestError(404, 'Not found');
    }

    const server = createServer(async (request, response) => {
        try {
            if (limited(request)) throw new RequestError(429, 'Too many requests');
            await api(request, response, new URL(request.url, 'http://localhost'));
        } catch (problem) {
            const status = problem instanceof RequestError ? problem.status : 500;
            reply(response, status, {
                error: status === 500 ? 'Workshop error' : problem.message
            });
        }
    });

    return {
        server,
        database,
        listen(port, host = '127.0.0.1', callback) {
            if (host !== '127.0.0.1') throw new Error('The workshop binds loopback only');
            statements.cleanSessions.run(iso(now));
            return server.listen(port, host, callback);
        },
        close() {
            return new Promise(resolve => server.close(() => {
                database.close();
                resolve();
            }));
        }
    };
}
