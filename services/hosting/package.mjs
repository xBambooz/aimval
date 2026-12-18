import { copyFileSync, chmodSync, mkdirSync, readFileSync, readdirSync, writeFileSync } from 'node:fs';
import { join, dirname, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { digest, windowsDlls } from './game.mjs';
import { mapInfo } from '../lobby/catalog.mjs';
import { supportedAgents } from '../lobby/community.mjs';

const root = fileURLToPath(new URL('../../',import.meta.url));
function releaseFeed(file, map) {
    const doc = JSON.parse(readFileSync(file,'utf8'));
    const scenes = Array.isArray(doc.setups) && doc.setups.filter(s =>
        s?.approved === true && !s.draft && s.source !== 'draft');
    if (doc.map !== map || doc.draft || doc.approved === false || !scenes.length ||
        (doc.revision !== undefined && (!Number.isSafeInteger(doc.revision) || doc.revision < 1)))
        throw Error('Missing approved scenes for ' + map + '.');
    const spawn = ({area,yaw}) => {
        if (!Array.isArray(area) || area.length !== 2 || !area.every(p =>
            Array.isArray(p) && p.length === 3 && p.every(Number.isFinite)) ||
            !Array.isArray(yaw) || yaw.length !== 2 || !yaw.every(Number.isFinite))
            throw Error('Invalid approved spawn.');
        return {area,yaw};
    };
    const ids = new Set();
    const setups = scenes.map(({id,name,freezeSeconds,timeLimit,weight,smokes,sides}) => {
        if (typeof id !== 'string' || !id || ids.has(id) || typeof name !== 'string' ||
            ![freezeSeconds,timeLimit,weight].every(Number.isFinite)) throw Error('Invalid approved scene.');
        ids.add(id);
        const scene = {id,name,freezeSeconds,timeLimit,weight,sides:{}};
        if (smokes?.length) scene.smokes = smokes.map(({agent,x,y,z,delay = 0}) => {
            if (typeof agent !== 'string' || ![x,y,z,delay].every(Number.isFinite)) throw Error('Invalid smoke.');
            return {agent,x,y,z,delay};
        });
        for (const role of ['attacker','defender']) {
            const side = sides[role];
            const out = scene.sides[role] = {loadout:'rifle-heavy',spawn:spawn(side.spawn)};
            if (side.alts?.length) out.alts = side.alts.map(spawn);
        }
        return scene;
    });
    // HQ exports have no sequence number. This identifies bundled content only, never feed ordering.
    const revision = doc.revision ?? 1 + parseInt(digest(JSON.stringify({map,setups})).slice(0,12),16);
    return JSON.stringify({map,revision,setups});
}
export function pack(target, binary, published, output, node) {
    if (!['win-x64','linux-x64','linux-arm64'].includes(target)) throw Error('Unknown server target.');
    const win = target === 'win-x64';
    const version = JSON.parse(readFileSync(join(root,'vcpkg.json'),'utf8'))['version-string'];
    const maps = readdirSync(published).filter(name => /^[a-z0-9-]+\.json$/.test(name))
        .map(name => name.slice(0,-5)).filter(map => map !== 'random' && mapInfo(map)?.id === map);
    if (!maps.length) throw Error('No approved scenes found. Supply the published export directory.');
    const feeds = maps.map(map => [map,releaseFeed(join(published,map + '.json'),map)]);
    const hashes = Object.fromEntries(feeds.map(([map,feed]) => [map,digest(feed)]));
    const rules = ['duels','player-loadout','smokes','upstream-drills','upstream-weapons','upstream','valorant']
        .map(name => name + '.json');
    mkdirSync(output);
    function copy(file, source = join(root,file)) {
        const dest = join(output,file);
        mkdirSync(dirname(dest),{recursive:true});
        copyFileSync(source,dest);
    }
    for (const name of ['game','host','main','update']) copy('services/hosting/' + name + '.mjs');
    for (const name of ['community','game-status','rooms','result-delivery']) copy('services/lobby/' + name + '.mjs');
    for (const name of ['index.html','ui.js','style.css']) copy('apps/server_manager/' + name);
    mkdirSync(join(output,'data','duels'),{recursive:true});
    for (const [map,feed] of feeds) writeFileSync(join(output,'data','duels',map + '.json'),feed);
    for (const rule of rules) copy('data/rulesets/' + rule);
    copy('data/map-doors.json');
    copy('data/duels/bot-ranks.json');
    copy('README.md',join(root,'services/hosting/README.md'));
    writeFileSync(join(output,'catalog.json'),JSON.stringify({maps,hashes,rules,agents:supportedAgents,capacity:64,target,version}));
    if (win) {
        copy('aimval_server.exe',binary);
        for (const dll of windowsDlls) copy(dll,join(dirname(binary),dll));
        copy('node.exe',node);
        copy('start.bat',join(root,'apps/server_manager/start.bat'));
    } else {
        copy('aimval_server',binary);
        copy('Dockerfile',join(root,'services/hosting/Dockerfile'));
        writeFileSync(join(output,'start.sh'),readFileSync(join(root,'services/hosting/start.sh'),'utf8').replaceAll('\r\n','\n'));
        for (const file of ['aimval_server','start.sh']) chmodSync(join(output,file),0o755);
    }
}
if (process.argv[1] && resolve(process.argv[1]) === fileURLToPath(import.meta.url))
    pack(...process.argv.slice(2));
