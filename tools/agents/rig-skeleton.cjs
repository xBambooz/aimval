'use strict';
// Dumps the runtime 117-bone agent rig (content/agents/rig.pack) in its armed idle pose as
// world matrices, so a custom character can be skinned to the same bones.
// Usage: node tools/agents/rig-skeleton.cjs <out.json> [rig.pack] [base]
//   base  rig.bases key to overlay on the bind table, or 'bind' for the bind table alone
//         (default stand:vandal, the pose the extracted KAY/O mesh is baked in)
const fs = require('node:fs');
const path = require('node:path');
const repo = path.resolve(__dirname, '../..');
const out = process.argv[2];
const packFile = process.argv[3] || path.join(repo, 'content/agents/rig.pack');
const baseName = process.argv[4] || 'stand:vandal';
if (!out) throw new Error('usage: rig-skeleton.cjs <out.json> [rig.pack]');

const buffer = fs.readFileSync(packFile);
if (buffer.toString('ascii', 0, 8) !== 'AIMVALPK') throw new Error('Invalid pack ' + packFile);
let at = 36;
const u64 = () => { const v = Number(buffer.readBigUInt64LE(at)); at += 8; return v; };
const str = () => { const n = u64(); const s = buffer.toString('utf8', at, at + n); at += n; return s; };
for (let i = 0; i < 5; i++) u64();
const blobs = {};
const count = u64();
for (let i = 0; i < count; i++) {
  const name = str();
  const length = u64();
  blobs[name] = buffer.subarray(at, at + length);
  at += length;
}
const rig = JSON.parse(blobs['rig.json'].toString('utf8'));

function decode(text, rows, stride) {
  const bytes = Buffer.from(text, 'base64');
  const result = [];
  for (let i = 0; i < rows; i++) {
    const row = [];
    for (let k = 0; k < stride; k++) row.push(bytes.readInt16LE((i * stride + k) * 2));
    result.push(row);
  }
  return result;
}
const normalize = q => { const n = Math.hypot(...q); return n > 0 ? q.map(v => v / n) : [0, 0, 0, 1]; };
function matrix(t, q) {
  const [x, y, z, w] = normalize(q);
  return [
    1 - 2 * (y * y + z * z), 2 * (x * y + w * z), 2 * (x * z - w * y), 0,
    2 * (x * y - w * z), 1 - 2 * (x * x + z * z), 2 * (y * z + w * x), 0,
    2 * (x * z + w * y), 2 * (y * z - w * x), 1 - 2 * (x * x + y * y), 0,
    t[0], t[1], t[2], 1];
}
function multiply(a, b) {
  const r = new Array(16).fill(0);
  for (let c = 0; c < 4; c++) for (let row = 0; row < 4; row++) {
    let sum = 0;
    for (let k = 0; k < 4; k++) sum += a[k * 4 + row] * b[c * 4 + k];
    r[c * 4 + row] = sum;
  }
  return r;
}
const n = rig.names.length;
const bindT = decode(rig.bind.t, n, 3), bindQ = decode(rig.bind.q, n, 4);
const local = rig.names.map((_, i) => matrix(bindT[i], bindQ[i]));
if (baseName !== 'bind') {
  const base = rig.bases[baseName];
  if (!base) throw new Error('No base ' + baseName + ' in ' + Object.keys(rig.bases).join(', '));
  // openVaim 1.5.0 stores base poses as [offset, length] parts of models.bin, older packs as base64.
  const field = value => Array.isArray(value) ? blobs['models.bin'].subarray(value[0], value[0] + value[1]).toString('base64') : value;
  const baseT = decode(field(base.t), rig.animated.length, 3), baseQ = decode(field(base.q), rig.animated.length, 4);
  rig.animated.forEach((bone, i) => { local[bone] = matrix(baseT[i], baseQ[i]); });
}
const parents = rig.bind.parents;
const world = [];
for (let i = 0; i < n; i++) world.push(parents[i] < 0 ? local[i] : multiply(world[parents[i]], local[i]));
fs.writeFileSync(out, JSON.stringify({ names: rig.names, parents, animated: rig.animated, world }));
console.log(`Wrote ${n} bones to ${out}`);
