import { createHash } from 'node:crypto';
import { mkdirSync, readFileSync, readdirSync, renameSync, unlinkSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';

// The lobby deduplicates by issuer and sceneId. Never rebind a queued session to a new listing.
export function delivery(state, secret, post) {
    const issuer = createHash('sha256').update(secret).digest('hex');
    const dir = join(state,'results',issuer);
    mkdirSync(dir,{recursive:true,mode:0o700});
    const pending = new Map();
    let active, timer;
    const filename = id => join(dir,createHash('sha256').update(id).digest('hex') + '.json');
    for (const name of readdirSync(dir)) {
        if (!/^[a-f0-9]{64}\.json$/.test(name)) continue;
        try {
            const item = JSON.parse(readFileSync(join(dir,name),'utf8'));
            if (item.issuer !== issuer || filename(item.body.sceneId) !== join(dir,name)) throw Error();
            pending.set(item.body.sceneId,item);
        } catch { throw Error('Check saved result files.'); }
    }
    function save(item) {
        const file = filename(item.body.sceneId);
        writeFileSync(file + '.tmp',JSON.stringify(item),{mode:0o600});
        renameSync(file + '.tmp',file);
    }
    async function drain() {
        for (const [id,item] of pending) {
            if (item.next > Date.now()) continue;
            try {
                await post('results',item.body);
            } catch (error) {
                const status = error?.status;
                if ((!status || status >= 500 || [403,408,425,429].includes(status)) && ++item.attempt < 10) {
                    item.next = Date.now() + Math.min(60000,500 * 2 ** item.attempt);
                    save(item);
                    continue;
                }
                if (status !== 409) console.error('Scene result delivery failed.');
            }
            unlinkSync(filename(id));
            pending.delete(id);
        }
    }
    function run() {
        if (active) return active;
        clearTimeout(timer);
        active = drain().catch(() => console.error('Check result storage.')).finally(() => {
            active = null;
            let next = Infinity;
            for (const item of pending.values()) next = Math.min(next,item.next);
            if (pending.size) timer = setTimeout(run,Math.max(100,next - Date.now())).unref();
        });
        return active;
    }
    if (pending.size) run();
    return (code,entry) => {
        if (entry?.completed !== true || entry.practice !== false || !Array.isArray(entry.players) ||
            entry.players.length !== 2 || typeof entry.sceneId !== 'string' ||
            !/^[a-zA-Z0-9_.:-]{1,96}$/.test(entry.sceneId) || pending.has(entry.sceneId)) return;
        const {sceneId,players} = entry;
        const item = {issuer,attempt:0,next:0,body:{code,sceneId,players,completed:true,practice:false}};
        save(item);
        pending.set(sceneId,item);
        return run();
    };
}
