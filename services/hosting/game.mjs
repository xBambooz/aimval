import { spawn } from 'node:child_process';
import { createInterface } from 'node:readline';
import { copyFileSync, mkdirSync, rmSync, readFileSync, readdirSync, writeFileSync } from 'node:fs';
import { createHash } from 'node:crypto';
import { join } from 'node:path';
import { listRooms, arenaRoomId } from '../lobby/rooms.mjs';
import { queryGameStatus } from '../lobby/game-status.mjs';
import { gameUdpVersion } from '../lobby/community.mjs';
import { save } from './host.mjs';

export const windowsDlls = ['libcrypto-3-x64.dll','fastgltf.dll','meshoptimizer.dll','simdjson.dll'];
export const digest = bytes => createHash('sha256').update(bytes).digest('hex');

export class Game {
    lines = [];
    constructor(root, state, catalog, launch = spawn) {
        this.launch = launch;
        this.root = root;
        this.hashes = catalog.hashes;
        this.dir = join(state, 'runtime');
        this.binary = process.platform === 'win32' ? 'aimval_server.exe' : 'aimval_server';
        mkdirSync(join(this.dir,'data','duels'), {recursive:true});
        mkdirSync(join(this.dir,'data','rulesets'), {recursive:true});
        copyFileSync(join(root,this.binary), join(this.dir,this.binary));
        // Packages from the Dev feed also bundle the MSVC runtime DLLs.
        if (process.platform === 'win32')
            for (const dll of readdirSync(root).filter(name => /\.dll$/i.test(name)))
                copyFileSync(join(root,dll),join(this.dir,dll));
        for (const file of ['duels/bot-ranks.json', ...catalog.rules.map(name => 'rulesets/' + name)])
            copyFileSync(join(root,'data',file), join(this.dir,'data',file));
    }
    get running() { return !!this.child; }
    check({map}) {
        const bytes = readFileSync(join(this.root,'data','duels',map + '.json'));
        if (digest(bytes) !== this.hashes?.[map]) throw Error('Restore approved scenes for ' + map + '.');
        return bytes;
    }
    async info() {
        const rooms = await listRooms({port:this.admin, secret:this.secret});
        const arena = rooms.find(room => room.id === arenaRoomId && room.mode === 'arena');
        if (!arena || !Number.isInteger(arena.humans)) throw Error('Arena unavailable.');
        return arena;
    }
    async start({name, port, map, capacity, abilities, allowedAgents, forceDefaultModel}) {
        const scenes = join(this.dir,'data','duels',map);
        rmSync(scenes + '.cache.json', {force:true});
        writeFileSync(scenes + '.json',this.check({map}));
        save(join(this.dir,'aimval-server.json'), {name, adminOnGamePort:false, maxRooms:capacity,
            arena:{map,capacity,abilities,allowedAgents,forceDefaultModel,weapon:'vandal'}});
        const env = {AIMVAL_LOBBY_SECRET:this.secret, AIMVAL_ADMIN_BIND:'127.0.0.1', AIMVAL_ADMIN_PORT:'0',
            SystemRoot:process.env.SystemRoot, TEMP:process.env.TEMP, TMP:process.env.TMP};
        this.admin = null;
        const child = this.child = this.launch(join(this.dir,this.binary), ['--port', String(port)],
            {cwd:this.dir, windowsHide:true, env});
        child.stdin.on('error', () => {});
        this.closed = new Promise(resolve => child.once('close', () => {
            this.child = null;
            resolve();
        }));
        try {
            await this.ready(child,port);
            const status = JSON.parse(await queryGameStatus('127.0.0.1', port));
            if (status.gameUdpVersion !== gameUdpVersion) throw Error('Update the game server and manager together.');
            const arena = await this.info();
            if (arena.map !== map || arena.capacity !== capacity) throw Error('Check arena map and capacity.');
            const agents = arena.allowedAgents ?? [];
            if (arena.abilities !== abilities || arena.forceDefaultModel !== forceDefaultModel ||
                !Array.isArray(agents) || agents.length !== allowedAgents.length ||
                !allowedAgents.every(agent => agents.includes(agent)))
                throw Error('The game server did not apply the selected agent settings.');
        } catch (error) {
            await this.stop();
            throw error;
        }
    }
    ready(child,port) {
        return new Promise((resolve,reject) => {
            const fail = () => reject(Error('Server failed to start. Check the UDP port and console.'));
            const timer = setTimeout(fail, 60000);
            child.once('error',fail);
            child.once('close', () => { clearTimeout(timer); fail(); });
            for (const input of [child.stdout, child.stderr]) {
                createInterface({input}).on('line', raw => {
                    if (raw.startsWith('AimVal result ')) {
                        try { this.result(JSON.parse(raw.slice('AimVal result '.length))); }
                        catch { console.error('Invalid arena result.'); }
                        return;
                    }
                    const line = raw.replaceAll(this.secret,'[hidden]').replace(/[\x00-\x1f]/g,'').slice(0,512);
                    this.lines.push(line);
                    if (this.lines.length > 100) this.lines.shift();
                    console.log(line);
                    const admin = /^AimVal room admin ready on UDP port (\d+)$/.exec(line);
                    if (admin) this.admin = Number(admin[1]);
                    if (line === 'AimVal server ready on UDP port ' + port && this.admin) {
                        clearTimeout(timer);
                        resolve();
                    }
                });
            }
        });
    }
    async stop() {
        if (!this.child) return;
        const child = this.child;
        child.stdin.end('stop\n');
        const timer = setTimeout(() => child.kill(), 4000);
        await this.closed;
        clearTimeout(timer);
    }
}
