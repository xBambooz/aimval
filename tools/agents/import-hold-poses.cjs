'use strict';
// Builds data/overrides/agents/holds.json: third person upper body hold poses per weapon class,
// taken from the game's 3P animations. aimval_import --agents merges them into rig.pack as
// `<motion>:<hold>` bases and clips next to the openVaim `<motion>:vandal` ones.
//
// Run it against a rig.pack built from the current upstream (aimval_import --agent rig), because
// the openVaim gait table decides which bases exist.
// Usage:
//   1. node tools/game-guard.mjs, then export the poses (actorx psa) with tools/skins/extract:
//        Extract.exe export "<regex below>" <dir> actorx
//        regex: Equippables/(Guns/Rifles/AK/S0/3P/Anims/TP_Core_AK_S0_(IdlePose_UB|CrouchPose_UB)
//          |Guns/Sidearms/(BasePistol|AutoPistol|Luger|Revolver|Slim)/S0/3P/Anims/TP_Core_[A-Za-z]+_S0_(IdlePose_UB|CrouchPose_UB)
//          |Melee/S0/3P/Anims/TP_Core_Melee_S0_(Idle_UB|CrouchIdle_UB))\.
//   2. node tools/agents/import-hold-poses.cjs <psa dir> [rig.pack]
//
// Proof the mapping is right: the AK idle and crouch poses reproduce the shipped
// stand:vandal and crouch:vandal bases on every non leg bone (y mirrored, translation rounded
// to whole units, rotation 16 bit). Each hold keeps the vandal base outside the bones the AK pose
// drives, so legs, face and anything unmatched stay as shipped. Reads the game exports only.
const fs = require('node:fs');
const path = require('node:path');

const repo = path.resolve(__dirname, '../..');
const psaDir = process.argv[2];
const packFile = process.argv[3] || path.join(repo, 'content/agents/rig.pack');
if (!psaDir) throw new Error('usage: import-hold-poses.cjs <psa dir> [rig.pack]');

function readPack(file) {
  const buffer = fs.readFileSync(file);
  if (buffer.toString('ascii', 0, 8) !== 'AIMVALPK') throw new Error('Invalid pack ' + file);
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
  return blobs;
}

function findFile(dir, name) {
  for (const entry of fs.readdirSync(dir, { withFileTypes: true })) {
    const full = path.join(dir, entry.name);
    if (entry.isDirectory()) {
      const found = findFile(full, name);
      if (found) return found;
    } else if (entry.name === name) {
      return full;
    }
  }
  return null;
}

// ActorX PSA: chunks of 32 byte headers (id[20], flag, record size, record count).
function readPsa(file) {
  const b = fs.readFileSync(file);
  const chunks = {};
  for (let i = 0; i < b.length;) {
    const id = b.toString('ascii', i, i + 20).split('\0')[0];
    const size = b.readInt32LE(i + 24), count = b.readInt32LE(i + 28);
    i += 32;
    chunks[id] = { size, count, data: b.subarray(i, i + size * count) };
    i += size * count;
  }
  const names = [];
  const bn = chunks.BONENAMES;
  for (let k = 0; k < bn.count; k++) names.push(bn.data.toString('ascii', k * bn.size, k * bn.size + 64).split('\0')[0]);
  const keys = chunks.ANIMKEYS;
  const pose = {};
  // Frame 0 keys come first: one 32 byte record per bone (pos 3f, quat 4f, time f).
  for (let k = 0; k < names.length; k++) {
    const o = k * 32;
    const f = i => keys.data.readFloatLE(o + i * 4);
    pose[names[k]] = { t: [Math.round(f(0)), Math.round(-f(1)), Math.round(f(2))], q: [f(3), -f(4), f(5), f(6)] };
  }
  return pose;
}

const blobs = readPack(packFile);
const rig = JSON.parse(blobs['rig.json'].toString('utf8'));
const models = blobs['models.bin'];
const names = rig.names;
const animated = rig.animated.map(i => names[i]);

function field(value, stride) {
  const raw = Array.isArray(value) ? models.subarray(value[0], value[0] + value[1]) : Buffer.from(value, 'base64');
  const out = [];
  for (let i = 0; i + stride * 2 <= raw.length; i += stride * 2) {
    const row = [];
    for (let k = 0; k < stride; k++) row.push(raw.readInt16LE(i + k * 2));
    out.push(row);
  }
  return out;
}
function basePose(name) {
  const base = rig.bases[name];
  if (!base) throw new Error('rig has no base ' + name);
  const t = field(base.t, 3), q = field(base.q, 4);
  const pose = {};
  animated.forEach((bone, i) => { pose[bone] = { t: t[i], q: q[i].map(v => v / 32767) }; });
  return pose;
}
const dot = (a, b) => Math.abs(a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3]);
const same = (a, b) => b && dot(a.q, b.q) > 0.9995 && a.t.every((v, i) => Math.abs(v - b.t[i]) <= 1);
const legs = new Set(['L_Foot', 'L_Foot_IKpv_IUE', 'L_Hip', 'L_IK_FootTarget', 'L_Knee', 'L_Knee_Ndl', 'Pelvis',
  'R_Foot', 'R_Foot_IKpv_IUE', 'R_Hip', 'R_IK_FootTarget', 'R_Knee', 'R_Knee_Ndl', 'R_Toe', 'L_Toe']);

const find = stem => { const f = findFile(psaDir, stem + '.psa'); if (!f) throw new Error('missing ' + stem); return readPsa(f); };
const refStand = find('TP_Core_AK_S0_IdlePose_UB'), refCrouch = find('TP_Core_AK_S0_CrouchPose_UB');

// Verify the reference: every non leg bone of stand:vandal and crouch:vandal must match the AK poses.
for (const [name, ref] of [['stand:vandal', refStand], ['crouch:vandal', refCrouch]]) {
  const base = basePose(name);
  const bad = animated.filter(b => !legs.has(b) && !same(base[b], ref[b]) && !/Brows/.test(b));
  if (bad.length) throw new Error(name + ' does not match the AK pose on ' + bad.join(','));
}

const holds = {
  pistol: ['TP_Core_BasePistol_S0_IdlePose_UB', 'TP_Core_BasePistol_S0_CrouchPose_UB'],
  autopistol: ['TP_Core_AutoPistol_S0_IdlePose_UB', 'TP_Core_AutoPistol_S0_CrouchPose_UB'],
  luger: ['TP_Core_Luger_S0_IdlePose_UB', 'TP_Core_Luger_S0_CrouchPose_UB'],
  revolver: ['TP_Core_Revolver_S0_IdlePose_UB', 'TP_Core_Revolver_S0_CrouchPose_UB'],
  slim: ['TP_Core_Slim_S0_IdlePose_UB', 'TP_Core_Slim_S0_CrouchPose_UB'],
  melee: ['TP_Core_Melee_S0_Idle_UB', 'TP_Core_Melee_S0_CrouchIdle_UB'],
};
// Every `<motion>:vandal` base of the rig (stand, walk and each gait direction, crouch variants)
// gets a twin per hold. Crouch motions use the crouch pose, the rest the standing one.
const motions = {};
for (const name of Object.keys(rig.bases)) {
  if (name.endsWith(':vandal')) {
    const motion = name.slice(0, -':vandal'.length);
    motions[motion] = motion.startsWith('crouch') ? 'crouch' : 'stand';
  }
}

function encode(pose) {
  const t = Buffer.alloc(animated.length * 6), q = Buffer.alloc(animated.length * 8);
  animated.forEach((bone, i) => {
    pose[bone].t.forEach((v, k) => t.writeInt16LE(Math.max(-32768, Math.min(32767, v)), i * 6 + k * 2));
    pose[bone].q.forEach((v, k) => q.writeInt16LE(Math.max(-32767, Math.min(32767, Math.round(v * 32767))), i * 8 + k * 2));
  });
  return { t: t.toString('base64'), q: q.toString('base64') };
}

const out = { source: 'game 3P anims TP_Core_*_S0 IdlePose_UB/CrouchPose_UB (VALORANT_13.09), frame 0', holds: {} };
for (const [hold, [stand, crouch]] of Object.entries(holds)) {
  const poses = { stand: find(stand), crouch: find(crouch) };
  out.holds[hold] = {};
  for (const [motion, kind] of Object.entries(motions)) {
    const vandal = basePose(motion + ':vandal');
    const ref = kind === 'stand' ? refStand : refCrouch;
    const target = poses[kind];
    const result = {};
    let replaced = 0;
    for (const bone of animated) {
      if (!legs.has(bone) && same(vandal[bone], ref[bone]) && target[bone]) {
        result[bone] = target[bone];
        replaced++;
      } else {
        result[bone] = vandal[bone];
      }
    }
    out.holds[hold][motion] = encode(result);
    if (motion === 'stand' || motion === 'crouch') console.log(hold, motion, 'replaced', replaced, 'of', animated.length);
  }
}
const file = path.join(repo, 'data/overrides/agents/holds.json');
fs.mkdirSync(path.dirname(file), { recursive: true });
fs.writeFileSync(file, JSON.stringify(out) + '\n', 'utf8');
console.log('wrote', file, fs.statSync(file).size, 'bytes');
