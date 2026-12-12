// Pipe official server stdout to this process on the lobby machine. Preserve normal console output.
import { createInterface } from 'node:readline';
import { communityPath } from './community.mjs';
import { delivery } from './result-delivery.mjs';

const prefix = 'AimVal result ';
const secret = process.env.AIMVAL_LOBBY_SECRET;
const port = Number(process.env.PORT ?? 7410);
if (!secret || !Number.isInteger(port) || port < 1 || port > 65535) throw Error('Invalid relay configuration');
let origin = 'http://127.0.0.1:' + port;
if (process.env.AIMVAL_PUBLIC_ORIGIN !== undefined) {
    try {
        const configured = process.env.AIMVAL_PUBLIC_ORIGIN;
        const url = new URL(configured);
        if (url.protocol !== 'https:' || url.username || url.password ||
            url.pathname !== '/' || url.search || url.hash ||
            !/^https:\/\/[^/?#@\\]+\/?$/i.test(configured)) throw Error();
        origin = url.origin;
    } catch { throw Error('Invalid relay configuration'); }
}
const submit = delivery(process.env.STATE_DIRECTORY || './state',secret,async (op,body) => {
    const response = await fetch(origin + communityPath, {
        method: 'POST', redirect: 'error', signal: AbortSignal.timeout(5000),
        headers: { Authorization: 'Bearer ' + secret, 'Content-Type': 'application/json' },
        body: JSON.stringify({op,...body})
    });
    await response.arrayBuffer();
    if (!response.ok) throw Object.assign(Error('Lobby rejected result.'),{status:response.status});
});
for await (const line of createInterface({ input: process.stdin })) {
    if (!line.startsWith(prefix)) {
        console.log(line.replaceAll(secret, '[hidden]'));
        continue;
    }
    try {
        submit('ARENA2',JSON.parse(line.slice(prefix.length)));
    } catch { console.error('Could not submit official result'); }
}
