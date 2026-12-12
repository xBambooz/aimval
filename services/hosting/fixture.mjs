// Isolated protocol fixture for test.mjs. Never included in the release.
import { createSocket } from 'node:dgram';
import { createHmac } from 'node:crypto';
import { readFileSync } from 'node:fs';
import { gameUdpVersion } from '../lobby/community.mjs';
import { arenaRoomId, adminProtocolVersion } from '../lobby/rooms.mjs';

const {arena} = JSON.parse(readFileSync('aimval-server.json','utf8'));
const status = createSocket('udp4');
const admin = createSocket('udp4');
const sign = bytes => createHmac('sha256',process.env.AIMVAL_LOBBY_SECRET).update(bytes).digest().subarray(0,16);
admin.on('message',(packet,peer) => {
    const send = reply => admin.send(reply,peer.port,peer.address);
    const prefix = kind => Buffer.concat([Buffer.from(adminProtocolVersion),Buffer.of(kind),packet.subarray(4,20)]);
    if (packet[3] === 8) send(Buffer.concat([prefix(9),Buffer.alloc(16,1)]));
    if (packet[3] === 22 && sign(packet.subarray(0,-16)).equals(packet.subarray(-16))) {
        const body = Buffer.from(JSON.stringify([{...arena,id:arenaRoomId,mode:'arena',humans:5}]));
        const reply = Buffer.concat([prefix(23),body]);
        send(Buffer.concat([reply,sign(reply)]));
    }
});
status.on('message',(_,peer) => status.send(JSON.stringify({gameUdpVersion}),peer.port,peer.address));
await new Promise(ok=>admin.bind(0,'127.0.0.1',ok));
await new Promise(ok=>status.bind(Number(process.argv[3]),'127.0.0.1',ok));
console.log('AimVal room admin ready on UDP port ' + admin.address().port);
console.log('AimVal server ready on UDP port ' + status.address().port);
process.stdin.on('data',chunk => { if (chunk.toString().trim() === 'stop') process.exit(0); });
