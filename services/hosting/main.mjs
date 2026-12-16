import { createServer } from 'node:http';
import { spawn } from 'node:child_process';
import { randomBytes } from 'node:crypto';
import { existsSync, readFileSync, mkdirSync, writeFileSync, rmSync } from 'node:fs';
import { join, resolve } from 'node:path';
import { createInterface } from 'node:readline';
import { fileURLToPath } from 'node:url';
import { communityPath, gameUdpVersion } from '../lobby/community.mjs';
import { Host, terms } from './host.mjs';
import { Game } from './game.mjs';

export async function serve(host, run) {
    const token = randomBytes(32).toString('hex');
    const server = createServer(async (req,res) => {
        res.setHeader('Cache-Control','no-store');
        res.setHeader('Content-Security-Policy',"default-src 'self'; frame-ancestors 'none'; base-uri 'none'; form-action 'none'");
        res.setHeader('Referrer-Policy','no-referrer');
        const address = '127.0.0.1:' + server.address().port;
        if (req.headers.host !== address) return res.writeHead(403).end();
        const file = new Map([['/','index.html'],['/style.css','style.css'],['/ui.js','ui.js']]).get(req.url);
        if (file && req.method === 'GET') {
            res.setHeader('Content-Type',file.endsWith('js') ? 'text/javascript' : file.endsWith('css') ? 'text/css' : 'text/html');
            return res.end(readFileSync(new URL('../../apps/server_manager/' + file,import.meta.url)));
        }
        if (req.url !== '/control' || req.method !== 'POST' || req.headers.origin !== 'http://' + address ||
            req.headers.authorization !== 'Bearer ' + token) return res.writeHead(403).end();
        res.setHeader('Content-Type','application/json');
        try {
            let body = '';
            req.setEncoding('utf8');
            for await (const chunk of req) {
                body += chunk;
                if (body.length > 16384) throw Error('Request too large.');
            }
            const {action,settings,preset,management,confirmed} = JSON.parse(body);
            if (action !== 'status') await run(async () => {
                if (action === 'accept' && confirmed === true) return host.accept();
                if (action === 'management' && typeof management === 'boolean' && host.data.accepted)
                    return host.persist({management});
                if (['stop','restart','configure'].includes(action) && confirmed !== true)
                    throw Error('Confirm this change first.');
                await host.action(action,settings,preset);
            });
            res.end(JSON.stringify(host.status()));
        } catch (e) {
            res.writeHead(400).end(JSON.stringify({error:e.code ? 'Check file permissions and installed content.' : e.message}));
        }
    });
    await new Promise((ok,fail) => server.once('error',fail).listen(0,'127.0.0.1',ok));
    return {server,url:'http://127.0.0.1:' + server.address().port + '/#' + token};
}

async function main() {
    const root = fileURLToPath(new URL('../../',import.meta.url));
    const dir = resolve(process.env.AIMVAL_STATE || join(root,'..','aimval-state'));
    mkdirSync(dir,{recursive:true,mode:0o700});
    const lock = join(dir,'manager.pid');
    try {
        const pid = Number(readFileSync(lock,'utf8'));
        if (pid !== process.pid) {
            process.kill(pid,0);
            throw Error('Manager already running.');
        }
        rmSync(lock);
    } catch (e) {
        if (e.code === 'ESRCH') rmSync(lock);
        else if (e.code !== 'ENOENT') throw e;
    }
    writeFileSync(lock,String(process.pid),{flag:'wx'});
    process.on('exit',() => rmSync(lock,{force:true}));
    const catalog = {...JSON.parse(readFileSync(join(root,'catalog.json'),'utf8')),gameUdpVersion};
    const host = new Host(dir,catalog,new Game(root,dir,catalog),'https://bambooz.dev' + communityPath);
    let queue = Promise.resolve(), closing = false, busy = false;
    const run = fn => {
        const job = queue.then(() => { if (!closing) return fn(); });
        queue = job.catch(() => {});
        return job;
    };
    const gui = process.argv.includes('--gui');
    if (!host.data.accepted && process.argv.includes('--accept-terms')) {
        console.log(terms);
        host.accept();
    }
    if (!gui && !host.data.accepted) throw Error(terms + '\nRun with --accept-terms to agree.');
    if (!gui) {
        if (process.argv.includes('--management')) host.persist({management:true});
        await host.action('start');
    }
    const ui = gui ? await serve(host,run) : null;
    if (ui && process.argv.includes('--no-browser')) {
        console.log('Local manager: ' + ui.url);
    } else if (ui) {
        console.log('Opening the local manager. Keep this window open.');
        if (process.platform === 'win32') spawn('rundll32.exe',['url.dll,FileProtocolHandler',ui.url],
            {windowsHide:true,stdio:'ignore'}).on('error',() => console.error('Could not open the default browser.'));
        else console.log(ui.url);
    }
    if (gui && host.data.accepted && process.argv.includes('--start'))
        run(() => host.action('start')).catch(e => console.error(e.message));
    // AimValServer.exe sets this flag file when a downloaded update waits for an empty server.
    const updateFlag = process.env.AIMVAL_UPDATE_FLAG;
    const tick = () => {
        if (updateFlag && !closing && existsSync(updateFlag) &&
            (!host.game.running || host.count === 0)) {
            console.log('Installing the downloaded update.');
            return quit(host.game.running ? 76 : 75);
        }
        if (busy) return;
        busy = true;
        run(() => host.tick()).catch(() => { host.message = 'Check the lobby connection.'; })
            .finally(() => { busy = false; });
    };
    const timer = setInterval(tick,3000);
    tick();
    const input = createInterface({input:process.stdin});
    async function quit(code = 0) {
        if (closing) return;
        closing = true;
        clearInterval(timer);
        input.close();
        ui?.server.close();
        await queue;
        await host.withdraw();
        await host.game.stop();
        process.exit(code);
    }
    for (const signal of ['SIGINT','SIGTERM','SIGHUP']) process.on(signal,quit);
    input.on('SIGINT',() => quit());
    input.on('line', line => {
        if (line === 'quit') return quit();
        if (line === 'status') return console.log(JSON.stringify(host.status()));
        if (!['start','stop','restart'].includes(line)) return console.log('start, stop, restart, status, quit');
        run(() => host.action(line)).catch(e => console.error(e.message));
    });
    console.log('AimVal manager ready');
}

if (process.argv[1] === fileURLToPath(import.meta.url)) main().catch(e => {
    console.error(e.message);
    process.exitCode = 1;
});
