import { randomBytes } from 'node:crypto';
import { existsSync, mkdirSync, readFileSync, renameSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { delivery } from '../lobby/result-delivery.mjs';

export const terms = 'I agree to run approved scenes only, protect player data and host credentials, and allow AimVal to check connectivity and process public match results.';
export const defaults = { name: 'AimVal Duels', port: 7000, visibility: 'private', map: 'ascent',
    capacity: 8, abilities: false, allowedAgents: [], forceDefaultModel: false };

export function validate(settings, catalog) {
    const s = settings;
    if (!s || Object.keys(s).sort().join() !== Object.keys(defaults).sort().join())
        throw Error('Supply all server settings and remove unknown fields.');
    if (typeof s.name !== 'string' || !s.name.trim() ||
        Buffer.byteLength(s.name) > 80 || /\p{C}/u.test(s.name))
        throw Error('Use a server name of 1 to 80 bytes.');
    if (!Number.isInteger(s.port) || s.port < 1024 || s.port > 65535)
        throw Error('Choose a UDP port from 1024 to 65535.');
    if (!['private', 'public'].includes(s.visibility)) throw Error('Choose private or public.');
    if (!catalog.maps.includes(s.map)) throw Error('Install approved scenes for this map.');
    if (!Number.isInteger(s.capacity) || s.capacity < 2 || s.capacity > catalog.capacity)
        throw Error('Choose a capacity from 2 to ' + catalog.capacity + '.');
    if (typeof s.abilities !== 'boolean' || typeof s.forceDefaultModel !== 'boolean' ||
        !Array.isArray(s.allowedAgents) || s.allowedAgents.some(a => !catalog.agents.includes(a)) ||
        new Set(s.allowedAgents).size !== s.allowedAgents.length || (s.abilities && !s.allowedAgents.length))
        throw Error('Check agent policy and select supported agents when enabling abilities.');
    return s;
}

export function save(path, value) {
    writeFileSync(path + '.tmp', JSON.stringify(value, null, 2), {mode: 0o600});
    renameSync(path + '.tmp', path);
}

export function community(url, secret) {
    const endpoint = new URL(url);
    if (endpoint.protocol !== 'https:' && !(endpoint.protocol === 'http:' &&
        ['127.0.0.1', '[::1]'].includes(endpoint.hostname))) throw Error('Use HTTPS for lobby access.');
    return async (op, fields = {}) => {
        const res = await fetch(endpoint, {method: 'POST', redirect: 'error', signal: AbortSignal.timeout(8000),
            headers: {'Content-Type': 'application/json', Authorization: 'Bearer ' + secret},
            body: JSON.stringify({...fields, op})});
        if (!res.ok) {
            // The lobby's rejection text is short and safe to show, so the manager can say why a listing failed.
            const reason = await res.json().then(body => typeof body?.error === 'string' ? body.error.slice(0, 120) : '', () => '');
            throw Object.assign(Error('Lobby ' + op + ' failed (' + res.status + ').'), {status: res.status, reason});
        }
        return res.json();
    };
}

export class Host {
    code = null;
    next = 0;
    count = null;
    message = '';
    pending = new Map();
    constructor(dir, catalog, game, url) {
        mkdirSync(dir, {recursive: true, mode: 0o700});
        this.file = join(dir, 'settings.json');
        this.catalog = catalog;
        this.game = game;
        this.dir = dir;
        game.result = entry => {
            if (this.code && this.data.settings.visibility === 'public') return this.submit(this.code,entry);
        };
        this.url = url;
        this.data = existsSync(this.file) ? JSON.parse(readFileSync(this.file, 'utf8')) :
            {settings: {...defaults, map: catalog.maps[0], port: Number(process.env.SERVER_PORT ?? defaults.port)},
                presets: {}, accepted: false, management: false};
        this.key = join(dir, 'host.key');
        if (this.data.accepted === true) this.connect();
        else this.data.accepted = false;
    }
    connect() {
        const secret = readFileSync(this.key, 'utf8').trim();
        if (!/^[a-f0-9]{64}$/.test(secret)) throw Error('Restore the original host.key.');
        this.post = community(this.url, secret);
        this.submit = delivery(this.dir,secret,this.post);
        this.game.secret = secret;
    }
    accept() {
        if (this.data.accepted) return;
        if (!existsSync(this.key)) writeFileSync(this.key, randomBytes(32).toString('hex'), {flag:'wx', mode:0o600});
        this.connect();
        this.persist({accepted: true});
    }
    persist(change) {
        const data = {...this.data, ...change};
        save(this.file, data);
        this.data = data;
    }
    status() {
        return {...this.data, running: this.game.running, count: this.count, code: this.code,
            message: this.message, console: this.game.lines, catalog: this.catalog, terms};
    }
    async withdraw() {
        if (this.code) {
            try { await this.post('withdraw', {code: this.code}); }
            catch { this.message = 'Withdrawal failed. The listing will expire.'; }
        }
        this.code = null;
        this.next = 0;
        this.count = null;
    }
    async action(action, settings, preset) {
        if (!this.data.accepted) throw Error('Accept the server terms first.');
        if (action === 'preset') {
            if (!/^[a-zA-Z0-9][a-zA-Z0-9 _-]{0,39}$/.test(preset ?? '')) throw Error('Choose a preset name.');
            this.persist({presets: {...this.data.presets, [preset]:validate(settings, this.catalog)}});
            return;
        }
        if (!['stop','start','restart','configure'].includes(action)) throw Error('Unknown action.');
        if (action === 'start' && this.game.running) return;
        const old = this.data.settings;
        const running = this.game.running;
        const next = action === 'configure' ? settings : old;
        if (action !== 'stop') {
            validate(next, this.catalog);
            this.game.check(next);
        }
        this.message = '';
        await this.withdraw();
        await this.game.stop();
        if (action === 'stop') return;
        try {
            if (running || action !== 'configure') await this.game.start(next);
            if (action === 'configure') this.persist({settings: next});
        } catch (error) {
            await this.game.stop();
            if (running) await this.game.start(old);
            throw error;
        }
    }
    async tick(now = Date.now()) {
        if (!this.post) return;
        const settings = this.data.settings;
        if (!this.game.running && this.code) await this.withdraw();
        if (this.game.running && now >= this.next) {
            this.next = now + 15000;
            let heartbeat = false;
            try {
                const info = await this.game.info();
                this.count = info.humans;
                if (settings.visibility === 'public') {
                    const {visibility, ...fields} = settings;
                    fields.map = info.map;
                    fields.sceneHash = this.catalog.hashes?.[info.map];
                    fields.gameUdpVersion = this.catalog.gameUdpVersion;
                    if (!this.code) {
                        const reply = await this.post('register', fields);
                        if (!/^[A-Z0-9]{6}$/.test(reply.code)) throw Error('Invalid lobby code.');
                        this.code = reply.code;
                    }
                    heartbeat = true;
                    await this.post('heartbeat', {...fields, code: this.code, count: this.count,
                        secondsLeft: info.secondsLeft});
                }
                this.message = '';
            } catch (e) {
                // Re-registering invalidates participant sessions even if the original lease survived.
                if (heartbeat && (!e.status || e.status >= 500 || [408,429].includes(e.status)))
                    this.next = now + 3000;
                else await this.withdraw();
                this.message = e.reason ? 'Not listed: ' + e.reason + ' (UDP port ' + settings.port + ').' :
                    'Check the game process, lobby and UDP forwarding on port ' + settings.port + '.';
            }
        }
        if (this.data.management !== true) return;
        const {commands} = await this.post('poll', {running: this.game.running, settings: this.data.settings});
        for (const {id, action, settings, until} of commands) {
            if (typeof id !== 'string' || !id || (until !== undefined && !(until > Date.now()))) continue;
            if (!this.pending.has(id)) {
                const ack = {id, ok:true};
                try {
                    if (!['start','stop','restart','configure'].includes(action)) throw Error();
                    await this.action(action, settings);
                } catch { ack.ok = false; ack.error = 'Check settings, approved scenes and UDP port.'; }
                this.pending.set(id, ack);
                if (this.pending.size > 256) this.pending.delete(this.pending.keys().next().value);
            }
            await this.post('ack', this.pending.get(id));
        }
    }
}
