import assert from 'node:assert/strict';
import { test } from 'node:test';
import { mkdirSync, mkdtempSync, readFileSync, readdirSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { createServer } from 'node:http';
import { createSocket } from 'node:dgram';
import { spawn, spawnSync } from 'node:child_process';
import { fileURLToPath } from 'node:url';
import { Game, windowsDlls } from './game.mjs';
import { delivery } from '../lobby/result-delivery.mjs';
import { directory } from '../lobby/directory.mjs';
import { gameUdpVersion, supportedAgents } from '../lobby/community.mjs';
import { Host, defaults, community, validate } from './host.mjs';
import { serve } from './main.mjs';
import { egg } from './eggs.mjs';
import { pack } from './package.mjs';

function fixture(t) {
    const path = mkdtempSync(join(tmpdir(),'aimval-host-'));
    t.after(() => rmSync(path,{recursive:true,force:true}));
    return path;
}
const catalog = {maps:['ascent'],hashes:{ascent:'a'.repeat(64)},agents:supportedAgents,capacity:64,gameUdpVersion};

test('manager, local controls and lobby directory with UDP reachability', async t => {
    const dir = fixture(t);
    const udp = createSocket('udp4');
    await new Promise(ok => udp.bind(0,'127.0.0.1',ok));
    t.after(() => udp.close());
    let version = 'wrong';
    udp.on('message',(msg,peer) => {
        assert.equal(msg.subarray(0,16).toString(),'AIMVAL_STATUS v1');
        udp.send(JSON.stringify({gameUdpVersion:version}),peer.port,peer.address);
    });
    const reports = [];
    const lobby = directory({now:Date.now,nextCode:()=>'ABC123',secret:'x'.repeat(64),
        approvedHashes:catalog.hashes,
        accounts:{sweep(){},record(body){reports.push(body);return {ok:true};}}});
    const ops = [];
    const http = createServer(async (req,res) => {
        let raw = '';
        for await (const chunk of req) raw += chunk;
        const body = JSON.parse(raw);
        ops.push(body.op);
        try { res.end(JSON.stringify(await lobby.handle(body,req,req.url === '/host'))); }
        catch (e) { res.writeHead(e.status ?? 500).end(JSON.stringify({error: e.message})); }
    });
    await new Promise(ok => http.listen(0,'127.0.0.1',ok));
    t.after(() => http.close());
    const url = 'http://127.0.0.1:' + http.address().port;
    const game = {running:false,lines:[],check(){},stop(){this.running=false;},
        start(s){ if (s.port === 1024) throw Error('busy'); this.running=true; },
        info(){ return {humans:3,map:'ascent'}; }};
    const host = new Host(dir,catalog,game,url);
    const ui = await serve(host,fn=>fn());
    t.after(() => ui.server.close());
    const {origin,hash} = new URL(ui.url);
    const control = (body,key=hash.slice(1),site=origin) => fetch(origin + '/control',{
        method:'POST',headers:{origin:site,authorization:'Bearer ' + key},body:JSON.stringify(body)});
    assert.equal((await control({},'wrong')).status,403);
    assert.equal((await control({},hash.slice(1),'https://example.org')).status,403);
    assert.equal((await control({action:'start'})).status,400);
    assert.equal((await control({action:'accept',confirmed:true})).status,200);
    const secret = readFileSync(host.key,'utf8');
    assert.equal((await (await control({action:'status'})).text()).includes(secret),false);
    assert.equal((await control({action:'restart'})).status,400);
    await host.action('start');
    await host.tick();
    assert.deepEqual(ops,[]);
    const settings = {...defaults,port:udp.address().port,visibility:'public',capacity:64,
        abilities:true,allowedAgents:['jett','neon','chamber','reyna','iso','raze']};
    await host.action('preset',settings,'Weekend');
    await host.action('configure',settings);
    await host.tick();
    assert.equal(host.code,null);
    assert.match(host.message,/^Not listed: .+UDP port \d+/);
    version = gameUdpVersion;
    await host.tick();
    assert.equal(host.code,'ABC123');
    assert.equal(lobby.list()[0].count,3);
    const result = {completed:true,practice:false,sceneId:'fixture',players:[{},{}]};
    await game.result({...result,practice:true});
    await game.result(result);
    assert.deepEqual(reports,[{...result,code:'ABC123',op:'results'}]);
    await host.tick(Date.now()+16000);
    assert.equal(ops.filter(op=>op==='heartbeat').length,2);
    const post = host.post;
    host.post = async () => { throw Error('offline'); };
    await host.tick(Date.now()+32000);
    assert.equal(host.code,'ABC123');
    host.post = post;
    await host.tick(Date.now()+36000);
    assert.equal(ops.filter(op=>op==='register').length,2);
    await assert.rejects(host.action('configure',{...settings,port:1024}),/busy/);
    assert.equal(game.running,true);
    assert.deepEqual(host.data.settings,settings);
    assert.equal(lobby.list().length,0);
    const dashboard = community(url + '/host',secret);
    host.persist({management:true});
    await host.tick();
    await dashboard('command',{action:'stop',confirm:true});
    await host.tick();
    assert.equal(game.running,false);
    assert.equal((await dashboard('status')).result.ok,true);
    assert.equal((await dashboard('status')).running,false);
    await dashboard('command',{action:'start',confirm:true});
    await host.tick();
    assert.equal(game.running,true);
    await dashboard('command',{action:'configure',confirm:true,settings:{...settings,visibility:'private'}});
    await host.tick();
    assert.equal(lobby.list().length,0);
    assert.equal(host.data.settings.visibility,'private');
    await game.result(result);
    assert.equal(reports.length,1);
    assert.deepEqual(new Host(dir,catalog,game,url).data.presets.Weekend,settings);
    assert.throws(()=>community('http://example.org',secret));
    for (const bad of [{capacity:65},{map:'../x'},{command:'run'},{abilities:true},{port:0},
        {allowedAgents:['none']},{allowedAgents:['jett','jett']}])
        assert.throws(()=>validate({...defaults,...bad},catalog));
});

test('portable release allowlist, first launch and panel formats', async t => {
    const dir = fixture(t);
    const binary = join(dir,'fixture');
    writeFileSync(binary,'inert fixture');
    writeFileSync(join(dir,'ascent.draft.json'),'{}');
    writeFileSync(join(dir,'host.key'),'do not copy');
    assert.throws(()=>pack('linux-x64',binary,dir,join(dir,'missing')),/approved/);
    const scene = join(dir,'ascent.json');
    writeFileSync(scene,JSON.stringify({map:'ascent',revision:1,setups:[]}));
    assert.throws(()=>pack('linux-x64',binary,dir,join(dir,'empty')),/approved/);
    const side = {spawn:{area:[[0,0,0],[1,1,1]],yaw:[0,1]}};
    const setup = {id:'test',name:'Test',freezeSeconds:1,timeLimit:20,weight:1,sides:{attacker:side,defender:side}};
    const exportScenes = setups => writeFileSync(scene,JSON.stringify({map:'ascent',setups}));
    exportScenes([setup,{...setup,approved:true,source:'draft'}]);
    assert.throws(()=>pack('linux-x64',binary,dir,join(dir,'unapproved')),/approved/);
    exportScenes([{...setup,approved:true,notes:'private',aimvalFlags:{},tags:['private']},
        {...setup,id:'ignored',approved:false}]);
    assert.throws(()=>pack('win-x64',binary,dir,join(dir,'incomplete'),binary),/dll/);
    for (const dll of windowsDlls) writeFileSync(join(dir,dll),dll);
    let revision;
    for (const target of ['win-x64','linux-x64','linux-arm64']) {
        const dest = join(dir,target);
        pack(target,binary,dir,dest,binary);
        const files = readdirSync(dest,{recursive:true});
        const feed = join(dest,'data','duels','ascent.json');
        const bytes = readFileSync(feed,'utf8');
        revision ??= JSON.parse(bytes).revision;
        assert(Number.isSafeInteger(revision) && revision > 0);
        assert.equal(JSON.parse(bytes).revision,revision);
        assert.deepEqual(JSON.parse(readFileSync(join(dest,'catalog.json'),'utf8')).agents,supportedAgents);
        assert.ok(JSON.parse(readFileSync(join(dest,'data','map-doors.json'),'utf8')).maps.duality);
        assert.doesNotMatch(bytes,/private|aimvalFlags|approved|ignored/);
        assert.equal(JSON.parse(bytes).setups[0].sides.attacker.loadout,'rifle-heavy');
        for (const dll of windowsDlls) assert.equal(files.includes(dll),target === 'win-x64');
        assert.ok(!files.some(f=>/draft|devtools|host\.key|settings\.json/.test(f)));
        assert.ok(files.includes(target === 'win-x64' ? 'start.bat' : 'start.sh'));
        if (target.startsWith(process.platform === 'win32' ? 'win' : 'linux')) {
            const child = spawnSync(process.execPath,['services/hosting/main.mjs'],{
                cwd:dest,env:{...process.env,AIMVAL_STATE:join(dir,'state')},encoding:'utf8',timeout:5000});
            assert.equal(child.status,1);
            assert.match(child.stderr,/--accept-terms/);
            const state = join(dir,'state');
            const bundle = JSON.parse(readFileSync(join(dest,'catalog.json'),'utf8'));
            const game = new Game(dest,state,bundle,(file,args,options) => {
                assert.match(file,/aimval_server(\.exe)?$/);
                assert.deepEqual(args,['--port',String(port)]);
                assert.equal(options.env.AIMVAL_ADMIN_BIND,'127.0.0.1');
                assert.equal(options.env.AIMVAL_ADMIN_PORT,'0');
                return spawn(process.execPath,[fileURLToPath(new URL('./fixture.mjs',import.meta.url)),...args],options);
            });
            const socket = createSocket('udp4');
            if (process.platform === 'win32') for (const dll of windowsDlls)
                assert.equal(readFileSync(join(game.dir,dll),'utf8'),dll);
            writeFileSync(feed,bytes.replace('Test','Changed'));
            await assert.rejects(game.start(defaults),/approved/);
            writeFileSync(feed,bytes);
            await new Promise(ok=>socket.bind(0,'127.0.0.1',ok));
            const port = socket.address().port;
            await new Promise(ok=>socket.close(ok));
            const host = new Host(state,bundle,game,'http://127.0.0.1');
            host.accept();
            await host.action('configure',{...defaults,port,abilities:true,allowedAgents:['jett','raze']});
            try {
                await host.action('start');
                await host.tick();
                assert.equal(host.count,5);
                await host.action('restart');
                assert.equal(game.running,true);
                const info = game.info.bind(game);
                game.info = async () => ({...await info(),allowedAgents:['jett']});
                await assert.rejects(host.action('restart'),/agent settings/);
                assert.equal(game.running,false);
            } finally { await game.stop(); }
            assert.equal(game.running,false);
        }
    }
    exportScenes([{...setup,approved:true,timeLimit:30}]);
    const changed = join(dir,'changed');
    pack('linux-x64',binary,dir,changed);
    assert.notEqual(JSON.parse(readFileSync(join(changed,'data/duels/ascent.json'),'utf8')).revision,revision);
    for (const pelican of [true,false]) {
        const data = egg(pelican);
        assert.equal(data.meta.version,pelican ? 'PLCN_v3' : 'PTDL_v2');
        assert.match(data.scripts.installation.script,/sha256sum -c/);
        assert.equal(data.config.stop,'quit');
    }
});

test('a lost acknowledgement survives restart under the original issuer and code', {timeout:8000}, async t => {
    const dir = fixture(t);
    const secret = 'a'.repeat(64);
    const scene = {sceneId:'retry-1',players:[{},{}],completed:true,practice:false};
    const helper = new URL('../lobby/result-delivery.mjs',import.meta.url).href;
    const first = spawnSync(process.execPath,['--input-type=module','-e',`
        import {delivery} from '${helper}';
        await delivery(process.argv[1],'a'.repeat(64),async () => { throw Error('lost'); })
            ('ABC123',JSON.parse(process.argv[2]));
    `,dir,JSON.stringify(scene)],{encoding:'utf8',windowsHide:true});
    assert.equal(first.status,0,first.stderr);
    const files = () => readdirSync(join(dir,'results'),{recursive:true}).filter(f=>f.endsWith('.json'));
    assert.equal(files().length,1);
    assert.ok(!readFileSync(join(dir,'results',files()[0]),'utf8').includes(secret));
    let wrong = 0;
    delivery(dir,'b'.repeat(64),async () => { wrong++; });
    const calls = [];
    const done = Promise.withResolvers();
    delivery(dir,secret,async (op,body) => {
        calls.push({op,...body});
        if (calls.length === 1) throw Object.assign(Error(),{status:503});
        setImmediate(done.resolve);
        throw Object.assign(Error(),{status:409});
    });
    const timeout = setTimeout(()=>done.reject(Error('No retry')),6000);
    t.after(()=>clearTimeout(timeout));
    await done.promise;
    assert.equal(wrong,0);
    assert.deepEqual(calls,Array(2).fill({op:'results',...scene,code:'ABC123'}));
    assert.deepEqual(files(),[]);
});

test('the Linux updater installs only a signed release with a matching checksum', async t => {
    const dir = fixture(t);
    const { generateKeyPairSync, createHash, sign } = await import('node:crypto');
    const { update } = await import('./update.mjs');
    const { publicKey, privateKey } = generateKeyPairSync('ed25519');
    const key = Buffer.from(publicKey.export({format:'jwk'}).x,'base64url').toString('hex');
    const release = join(dir,'release'), staged = join(dir,'staged');
    for (const [root,version] of [[release,'0.1.4'],[staged,'0.1.5']]) {
        mkdirSync(join(root,'services/hosting'),{recursive:true});
        writeFileSync(join(root,'services/hosting/main.mjs'),'');
        writeFileSync(join(root,'catalog.json'),JSON.stringify({version}));
    }
    const archive = join(dir,'server.tar.gz');
    assert.equal(spawnSync('tar',['-czf','server.tar.gz','-C','staged','.'],{cwd:dir}).status,0);
    const bytes = readFileSync(archive);
    const url = 'https://github.com/xBambooz/aimval/releases/download/v0.1.5/AimVal-Server-Linux-arm64.tar.gz';
    const feed = (doc, signer = privateKey) => {
        const body = Buffer.from(JSON.stringify(doc));
        return Buffer.concat([Buffer.from(sign(null,body,signer).toString('hex') + '\n'),body]);
    };
    const doc = sha256 => ({product:'server-linux',version:'0.1.5',packages:{'linux-arm64':{url,sha256}}});
    const good = createHash('sha256').update(bytes).digest('hex');
    const run = envelope => update(release,{key,arch:'arm64',get:async u => u === url ? bytes : envelope});
    const version = () => JSON.parse(readFileSync(join(release,'catalog.json'),'utf8')).version;
    await assert.rejects(run(feed(doc(good),generateKeyPairSync('ed25519').privateKey)),/signature/);
    await assert.rejects(run(feed(doc('0'.repeat(64)))),/checksum/);
    assert.equal(version(),'0.1.4');
    assert.equal(await run(feed(doc(good))),true);
    assert.equal(version(),'0.1.5');
    assert.equal(JSON.parse(readFileSync(join(dir,'release.previous/catalog.json'),'utf8')).version,'0.1.4');
    assert.equal(await run(feed(doc(good))),false);
    assert.deepEqual(readdirSync(dir).sort(),['release','release.previous','server.tar.gz','staged']);
});
