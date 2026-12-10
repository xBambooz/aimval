// Waits until the live game server has had zero rooms for a quiet period, then exits 0.
// Usage: node tools/server/wait-idle.mjs <ssh-alias> <volume-uuid> <udp-port> [quiet-seconds] [max-minutes]
import { execFileSync, spawnSync } from 'node:child_process';
import { existsSync } from 'node:fs';
import { listRooms } from './rooms.mjs';

const [alias, uuid, portText, quietText = '20', maxText = '60'] = process.argv.slice(2);
const port = Number(portText);
if (!alias || !/^[0-9a-f-]{36}$/.test(uuid ?? '') || !Number.isInteger(port)) {
    console.error('Usage: node tools/server/wait-idle.mjs <ssh-alias> <volume-uuid> <udp-port> [quiet-seconds] [max-minutes]');
    process.exit(2);
}
const gitSsh = 'C:/Program Files/Git/usr/bin/ssh.exe';
const sshProbe = spawnSync('ssh', ['-V'], { stdio: 'ignore' });
if (sshProbe.error && sshProbe.error.code !== 'ENOENT') throw sshProbe.error;
const ssh = sshProbe.error ? gitSsh : 'ssh';
if (ssh === gitSsh && !existsSync(gitSsh)) {
    throw new Error(`SSH was not found on PATH or at ${gitSsh}`);
}
const host = /^hostname (.+)$/m.exec(execFileSync(ssh, ['-G', alias], { encoding: 'utf8' }))?.[1];
const secret = execFileSync(ssh, ['-o', 'BatchMode=yes', alias,
    `sudo -n cat /var/lib/pterodactyl/volumes/${uuid}/lobby-secret.txt`], { encoding: 'utf8' }).trim();
const quiet = Number(quietText) * 1000;
const deadline = Date.now() + Number(maxText) * 60 * 1000;
let since = 0;
while (Date.now() < deadline) {
    try {
        // The standing arena is always listed. It only counts as busy while players are in it.
        const rooms = (await listRooms({ host, port, secret }))
            .filter(room => !(room.mode === 'arena' && room.humans === 0));
        if (rooms.length === 0) since ||= Date.now();
        else since = 0;
        if (since && Date.now() - since >= quiet) {
            console.log(`Game server idle for ${quietText} s`);
            process.exit(0);
        }
    } catch (error) {
        since = 0;
        console.error(error.message);
    }
    await new Promise(resolve => setTimeout(resolve, 2000));
}
console.error('The game server never went idle');
process.exit(1);
