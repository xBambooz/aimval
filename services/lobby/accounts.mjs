import { appendFileSync, readFileSync } from 'node:fs';
import { join } from 'node:path';
import { bearer, hash, id, requireValue, RequestError } from './directory.mjs';

const options = {
    avatars: ['Compass', 'Orbit', 'Summit', 'Bolt'],
    banners: ['Tide', 'Ember', 'Moss', 'Slate'],
    titles: ['Duelist', 'Scout', 'Anchor', 'Playmaker'],
    badges: ['Focus', 'Precision', 'Tempo', 'Resolve']
};
const empty = () => ({ wins: 0, losses: 0, draws: 0, kills: 0, deaths: 0, headshots: 0, hits: 0 });
const counters = Object.keys(empty());
function season(time) {
    const date = new Date(time);
    return date.getUTCFullYear() + '-Q' + (1 + Math.floor(date.getUTCMonth() / 3));
}

export function accountsService({ now, stateDirectory, discord = {
    clientId: process.env.DISCORD_CLIENT_ID, clientSecret: process.env.DISCORD_CLIENT_SECRET,
    origin: process.env.AIMVAL_PUBLIC_ORIGIN, fetch
} }) {
    const base = (discord.origin ?? '').replace(/\/$/, '') + '/aimval/lobby';
    const redirect = base + '/callback';
    const discordAvailable = Boolean(discord.clientId?.trim() && discord.clientSecret?.trim() &&
        typeof discord.fetch === 'function' && URL.canParse(discord.origin) &&
        new URL(discord.origin).protocol === 'https:' &&
        new URL(discord.origin).origin === discord.origin.replace(/\/$/, ''));
    const journal = stateDirectory && join(stateDirectory, 'duels.ndjson');
    const users = new Map(), providers = new Map(), results = new Map(), scores = new Map();
    const logins = new Map(), states = new Map(), tokens = new Map();
    function apply(event) {
        if (event.user) {
            users.set(event.user.id, event.user);
            providers.set(event.provider, event.user.id);
            return;
        }
        const result = event.remove ? results.get(event.remove) : event;
        if (!result || result.removed) return;
        if (event.remove) result.removed = true;
        else results.set(result.key, result);
        for (const row of result.players) {
            if (!row.account) continue;
            for (const period of ['lifetime', season(result.time)]) {
                if (!scores.has(period)) scores.set(period, new Map());
                const table = scores.get(period);
                const total = table.get(row.account) ?? empty();
                for (const key of counters) total[key] += (event.remove ? -1 : 1) * row[key];
                table.set(row.account, total);
            }
        }
    }
    if (journal) {
        try {
            for (const line of readFileSync(journal, 'utf8').split('\n')) if (line) apply(JSON.parse(line));
        } catch (error) {
            if (error.code !== 'ENOENT') throw error;
        }
    }
    function save(event) {
        if (journal) appendFileSync(journal, JSON.stringify(event) + '\n', { mode: 0o600 });
        apply(event);
    }
    function profile(key) {
        const user = users.get(key);
        requireValue(user, 'Player not found', 404);
        const period = season(now());
        return { ...user, period, url: base + '/players/' + key,
            season: scores.get(period)?.get(key) ?? empty(),
            lifetime: scores.get('lifetime')?.get(key) ?? empty() };
    }
    function identity(request) {
        if (!request.headers.authorization) return;
        const session = tokens.get(bearer(request));
        requireValue(session?.until > now(), 'Sign in again', 401);
        return session.account;
    }
    function account(body, request) {
        const { op, key } = body;
        if (op === 'profile') return { profile: profile(body.id) };
        if (op === 'standings') {
            const period = body.period ?? season(now());
            requireValue(typeof period === 'string' && /^(lifetime|\d{4}-Q[1-4])$/.test(period), 'Invalid period');
            const rows = [...(scores.get(period) ?? [])].filter(([, s]) => s.wins + s.losses + s.draws)
                .map(([key, score]) => ({ ...users.get(key), ...score }))
                .sort((a, b) => b.wins - a.wins || a.losses - b.losses || a.id.localeCompare(b.id));
            const previous = [...scores.keys()].filter(key => key !== 'lifetime' && key < season(now())).sort().reverse();
            return { period, previous, rows: rows.slice(0, 100) };
        }
        if (op === 'login') {
            requireValue(discordAvailable,
                'Discord sign-in is unavailable. Continue as a guest.', 503);
            requireValue(logins.size < 2048, 'Try again later', 429);
            const key = id(), state = id();
            logins.set(key, { state, until: now() + 300000 });
            states.set(state, key);
            const params = new URLSearchParams({ client_id: discord.clientId, redirect_uri: redirect,
                response_type: 'code', scope: 'identify', state, prompt: 'consent' });
            return { key, url: 'https://discord.com/oauth2/authorize?' + params };
        }
        if (op === 'poll' || op === 'cancel') {
            const login = logins.get(key);
            requireValue(login?.until > now(), 'Sign-in expired. Try again.', 410);
            if (op === 'poll' && !login.account && !login.failed) return { pending: true };
            logins.delete(key);
            states.delete(login.state);
            if (op === 'cancel') return { ok: true };
            requireValue(!login.failed, 'Sign-in canceled. Try again.', 409);
            const token = id();
            tokens.set(token, { account: login.account, until: now() + 30 * 86400000 });
            return { token, profile: profile(login.account), options };
        }
        const user = identity(request);
        requireValue(user, 'Sign in first', 401);
        if (op === 'logout') {
            tokens.delete(bearer(request));
            return { ok: true };
        }
        if (op === 'update') {
            const { avatar, banner, title, badges } = body;
            requireValue(options.avatars.includes(avatar) && options.banners.includes(banner)
                && options.titles.includes(title) && Array.isArray(badges) && badges.length <= 4
                && new Set(badges).size === badges.length && badges.every(b => options.badges.includes(b)),
                'Choose available cosmetics');
            const provider = [...providers].find(([, value]) => value === user)[0];
            save({ provider, user: { ...users.get(user), avatar, banner, title, badges } });
        } else requireValue(op === 'me', 'Unknown account operation');
        return { profile: profile(user), options };
    }
    async function callback(params) {
        const state = params.get('state');
        const pendingKey = states.get(state);
        const login = logins.get(pendingKey);
        requireValue(login?.until > now(), 'Invalid or expired sign-in');
        states.delete(state);
        try {
            const code = params.get('code');
            if (!code) throw Error();
            const token = await discord.fetch('https://discord.com/api/oauth2/token', {
                method: 'POST', signal: AbortSignal.timeout(8000),
                body: new URLSearchParams({ client_id: discord.clientId, client_secret: discord.clientSecret,
                    grant_type: 'authorization_code', code, redirect_uri: redirect })
            });
            if (!token.ok) throw Error();
            const { access_token } = await token.json();
            if (!access_token) throw Error();
            const response = await discord.fetch('https://discord.com/api/users/@me', {
                signal: AbortSignal.timeout(8000), headers: { Authorization: 'Bearer ' + access_token }
            });
            if (!response.ok) throw Error();
            const person = await response.json();
            if (!/^\d{1,24}$/.test(person.id) || typeof person.username !== 'string'
                || logins.get(pendingKey) !== login || login.until <= now()) throw Error();
            const provider = hash('discord:' + person.id);
            const existing = users.get(providers.get(provider));
            const name = (person.global_name || person.username).replace(/\p{C}/gu, '').slice(0, 32);
            const discordAvatar = typeof person.avatar === 'string'
                && /^[A-Za-z0-9_]{1,128}$/.test(person.avatar) ? person.avatar : '';
            const identity = { discordId: person.id,
                username: (person.username || '').replace(/\p{C}/gu, '').slice(0, 64),
                globalName: (person.global_name || '').replace(/\p{C}/gu, '').slice(0, 64),
                discordAvatar };
            const user = { ...(existing ?? { id: id().slice(0, 24), avatar: options.avatars[0],
                banner: options.banners[0], title: options.titles[0], badges: [] }), name, ...identity };
            if (!existing || existing.name !== name || existing.discordId !== identity.discordId
                || existing.username !== identity.username || existing.globalName !== identity.globalName
                || existing.discordAvatar !== identity.discordAvatar) save({ provider, user });
            login.account = user.id;
        } catch {
            login.failed = true;
            throw new RequestError(400, 'Sign-in failed or canceled. Try again.');
        }
    }
    function record(body, owner, sessions) {
        const { sceneId, players, code } = body;
        requireValue(body.completed === true && body.practice === false && typeof sceneId === 'string'
            && /^[a-zA-Z0-9_.:-]{1,96}$/.test(sceneId) && Array.isArray(players) && players.length === 2
            && players[0]?.session !== players[1]?.session, 'Expected a completed human scene');
        const key = hash(owner + ':' + sceneId);
        requireValue(!results.has(key), 'Scene already recorded', 409);
        const rows = players.map(player => {
            const session = sessions.get(player?.session);
            requireValue(session?.until > now() && session.owner === owner && session.code === code,
                'Invalid participant session', 403);
            requireValue(counters.every(k => Number.isInteger(player[k]) && player[k] >= 0 && player[k] <= 1000)
                && player.wins + player.losses + player.draws === 1 && player.kills === player.wins
                && player.deaths === player.losses && player.headshots <= player.hits
                && player.hits >= player.kills, 'Invalid scene counters');
            return { account: session.account, session: player.session,
                ...Object.fromEntries(counters.map(k => [k, player[k]])) };
        });
        requireValue(rows[0].wins === rows[1].losses && rows[0].losses === rows[1].wins
            && rows[0].kills === rows[1].deaths && rows[0].deaths === rows[1].kills
            && (!rows[0].account || rows[0].account !== rows[1].account), 'Expected distinct players and matching outcomes');
        if (!rows.some(row => row.account)) return { ok: true, skipped: true };
        save({ key, owner, code, sceneId, time: now(), players: rows });
        return { ok: true, key };
    }
    function sweep() {
        for (const [key, login] of logins) if (login.until <= now()) {
            states.delete(login.state);
            logins.delete(key);
        }
        for (const [key, token] of tokens) if (token.until <= now()) tokens.delete(key);
    }
    function remove(key) {
        requireValue(results.has(key) && !results.get(key).removed, 'Unknown or removed result', 404);
        save({ remove: key, time: now() });
    }
    return { account, callback, record, identity, sweep, remove, discordAvailable };
}
