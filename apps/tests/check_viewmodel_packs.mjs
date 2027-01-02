// Regression test for "Viewmodel mesh bone outside rig" (engine/render/viewmodel/viewmodel.cpp).
// Validates every local viewmodel pack and every source json/bin pair against its own skeleton,
// so a stale pack that no longer matches the rig fails here instead of at client startup.
// Usage: node apps/tests/check_viewmodel_packs.mjs [pack file or folder ...]
import assert from 'node:assert/strict';
import { existsSync, readdirSync, readFileSync, statSync, mkdtempSync, writeFileSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import * as zlib from 'node:zlib';
const {zstdCompressSync} = zlib;
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { validateEquip, validatePack, validatePair, validateSourcePair, sharedStem, isPlayerArms, validatePlayerArms, validateArmPoseMapping, readPackBlobs, isKnownAuxiliary, validateKnownAuxiliary } from './viewmodel-pack.cjs';

const repo = resolve(dirname(fileURLToPath(import.meta.url)), '../..');

// A one bone skeleton with one weighted vertex. Joint 1 is outside it, which is the exact
// mismatch that killed the Prelude chroma at startup.
function syntheticManifest(joint) {
  const skeleton = { names: ['Root'], parents: [-1], t: [0, 0, 0], q: [0, 0, 0, 1] };
  const mesh = { verts: 1, tris: 0 };
  return {
    arms: { ...mesh, skeleton }, gun: { ...mesh, skeleton }, anims: {},
    offsets: { 'arms.mesh': [0, 40], 'gun.mesh': [40, 40] }
  };
}

function syntheticBin(armsJoint, gunJoint) {
  const bin = Buffer.alloc(80);
  bin[32] = armsJoint; bin[36] = 255;
  bin[40 + 32] = gunJoint; bin[40 + 36] = 255;
  return bin;
}

// Prove the checker itself catches the failure before trusting its verdict on the packs.
assert.deepEqual(validatePair(syntheticManifest(0), syntheticBin(0, 0)), []);
const mismatch = validatePair(syntheticManifest(0), syntheticBin(0, 1));
assert.equal(mismatch.length, 1, 'a weighted joint outside the skeleton must be rejected');
assert.match(mismatch[0], /gun: 1 weighted vertices use bone 1 outside the 1-bone skeleton/);

const equip = {
  arms: { frames: 1, duration: 1, format: 'trs32', bones: [1] },
  offsets: { 'arms.anim': [0, 40] }
};
assert.match(validateEquip(equip, Buffer.alloc(40), 1, 1)[0],
    /arms: clip bone 1 outside the 1-bone rig/);

// Equip and primary animations have distinct binary formats. A valid
// quantized equip is 2 bytes per animated component plus separate held/scaled
// sections, while ordinary non-trs32 primary clips still require float32.
const quantizedEquip = {
  tScale: 100, qScale: 1000,
  arms: {frames: 2, duration: 1, bones: ['Root'], hold: ['Held'], scaleBones: ['Root']},
  offsets: {'arms.anim': [0, 28], 'arms.hold': [28, 28], 'arms.scale': [56, 24]}
};
const quantBytes = Buffer.alloc(80);
assert.deepEqual(validateEquip(quantizedEquip, quantBytes, 1, 1), []);
const changed = edits => Object.assign(structuredClone(quantizedEquip), edits);
assert.match(validateEquip(changed({tScale: 0}), quantBytes, 1, 1)[0], /invalid quantized equip scales/);
const badAnim = structuredClone(quantizedEquip);
badAnim.offsets['arms.anim'][1] = 27;
assert.match(validateEquip(badAnim, quantBytes, 1, 1)[0], /arms.anim: packed track section 27 bytes, needs 28/);
const badHold = structuredClone(quantizedEquip);
badHold.offsets['arms.hold'][1] = 27;
assert.match(validateEquip(badHold, quantBytes, 1, 1)[0], /arms.hold: packed track section 27 bytes, needs 28/);
const badScale = structuredClone(quantizedEquip);
badScale.offsets['arms.scale'][1] = 23;
assert.match(validateEquip(badScale, quantBytes, 1, 1)[0], /arms.scale: packed track section 23 bytes, needs 24/);
const badBone = structuredClone(quantizedEquip);
badBone.arms.hold = [1];
assert.match(validateEquip(badBone, quantBytes, 1, 1)[0], /arms.hold: expected named bone array/);
const nonFinite = Buffer.from(quantBytes);
nonFinite.writeFloatLE(Infinity, 56);
assert.match(validateEquip(quantizedEquip, nonFinite, 1, 1)[0], /non-finite packed scale frame/);
const missingHold = structuredClone(quantizedEquip);
delete missingHold.offsets['arms.hold'];
assert.match(validateEquip(missingHold, quantBytes, 1, 1)[0], /arms.hold: missing binary range/);
const emptyAnimated = {
  tScale: 100, qScale: 1000, arms: {frames: 1, duration: 1, bones: [], hold: ['Root']},
  offsets: {'arms.anim': [0, 0], 'arms.hold': [0, 28]}
};
assert.deepEqual(validateEquip(emptyAnimated, Buffer.alloc(28), 1, 1), []);
const floatManifest = syntheticManifest(0);
floatManifest.anims.gunFire = {frames: 1, duration: 1, bones: [0]};
floatManifest.offsets['gunFire.anim'] = [80, 28];
assert.deepEqual(validatePair(floatManifest, Buffer.concat([syntheticBin(0,0),Buffer.alloc(28)])), []);
floatManifest.offsets['gunFire.anim'][1] = 14;
assert.match(validatePair(floatManifest, Buffer.concat([syntheticBin(0,0),Buffer.alloc(28)]))[0], /needs 28/);
assert.deepEqual(validateEquip({arms:{frames:1,duration:1,format:'trs32',bones:[0]},
  offsets:{'arms.anim':[0,40]}}, Buffer.alloc(40), 1, 1), []);
assert.equal(sharedStem('naru-kami-blue'), 'naru-kami');
assert.equal(sharedStem('gaia-vandal-blue'), 'gaia-vandal-white');
assert.equal(sharedStem('unrelated-standard'), 'unrelated-standard');

// Native *-player-arms packs have no gun rig. They still need an actual
// arm mesh with valid dimensions, rig, weighted joints and triangle indices.
const armOnly = {
  arms: {verts: 1, tris: 1, skeleton: {names:['Root'],parents:[-1],t:[0,0,0],q:[0,0,0,1]}},
  offsets: {'arms.mesh':[0,46]}
};
const armBytes = Buffer.alloc(46);
armBytes[36] = 255;
assert.deepEqual(validatePlayerArms(armOnly, armBytes), []);
assert.deepEqual(validateArmPoseMapping(armOnly, armBytes, ['Root'], 'fixture-player-arms'), []);
assert.match(validateArmPoseMapping(armOnly, armBytes, [], 'fixture-player-arms')[0], /unposed bone Root/);
assert.deepEqual(validateSourcePair('fixture-player-arms', armOnly, armBytes), []);
assert.ok(validateSourcePair('fixture-other', armOnly, armBytes).length, 'non-arm layout must still fail');
const outsideJoint = Buffer.from(armBytes);
outsideJoint[32] = 1;
assert.match(validatePlayerArms(armOnly, outsideJoint)[0], /bone 1 outside/);
const outsideIndex = Buffer.from(armBytes);
outsideIndex.writeUInt16LE(1, 40);
assert.match(validatePlayerArms(armOnly, outsideIndex)[0], /mesh index 0 outside/);
assert.match(validatePlayerArms(armOnly, armBytes.subarray(0,45))[0], /binary range|exceeds/);
const badArmRig = structuredClone(armOnly);
badArmRig.arms.skeleton.parents[0] = 0;
assert.match(validatePlayerArms(badArmRig, armBytes)[0], /parent 0 must precede/);
const badArmMesh = structuredClone(armOnly);
badArmMesh.arms.tris = 0;
assert.match(validatePlayerArms(badArmMesh, armBytes)[0], /invalid mesh size/);
const badArmUv = structuredClone(armOnly);
badArmUv.offsets['arms.uv1'] = [46, 0];
assert.match(validatePlayerArms(badArmUv, armBytes)[0], /truncated UV1/);
const badArmTangent = structuredClone(armOnly);
badArmTangent.arms.tangentOffset = 46;
assert.match(validatePlayerArms(badArmTangent, armBytes)[0], /invalid tangent range/);
const missingArm = {offsets:{}};
assert.ok(validatePlayerArms(missingArm, armBytes).length);

// Exact staged legacy exports: implicit arm bytes are accepted only for the
// known dimensions and absent offsets, without modifying the payload.
const legacySpec = {arms:{...armOnly.arms, verts:9159, tris:14822}};
const legacyBytes = Buffer.alloc(455292);
assert.deepEqual(validateSourcePair('chamber-player-arms', legacySpec, legacyBytes), []);
assert.ok(validateSourcePair('chamber-player-arms', legacySpec, legacyBytes.subarray(0,-1)).length);
assert.ok(validateSourcePair('fixture-player-arms', legacySpec, legacyBytes).length);
assert.ok(validateSourcePair('chamber-player-arms', {...legacySpec, offsets:{}}, legacyBytes).length);
assert.ok(!Object.hasOwn(legacySpec, 'offsets'));

const kit = structuredClone(armOnly);
kit.anims = {};
const kitNames = ['dashN','dashS','dashE','dashW','smokeIntro','smokeLoop','smokeOutro','updraft'];
for (const [i,name] of kitNames.entries()) {
  kit.anims[name] = {frames:1,duration:1,format:'trs32',bones:[0]};
  kit.offsets[name+'.anim'] = [46+i*40,40];
}
const kitBin = Buffer.concat([armBytes,Buffer.alloc(kitNames.length*40)]);
assert.deepEqual(validateSourcePair('jett-kit',kit,kitBin), []);
const badKit = structuredClone(kit);
badKit.anims.dashN.bones=[1];
assert.match(validateSourcePair('jett-kit',badKit,kitBin)[0],/outside/);
delete badKit.anims.dashW;
assert.ok(validateSourcePair('jett-kit',badKit,kitBin).some(x=>x.includes('missing dashW')));

const familiar = {skeleton:armOnly.arms.skeleton,mesh:{verts:1,tris:1},mount:{},materials:[],
  offsets:{mesh:[0,46],'reload.anim':[46,40],'inspect.anim':[86,40]},
  clips:{reload:{frames:1,duration:1,format:'trs32',bones:[0]},
    inspect:{frames:1,duration:1,format:'trs32',bones:[0]}}};
const familiarBin=Buffer.concat([armBytes,Buffer.alloc(80)]);
assert.deepEqual(validateSourcePair('evori-familiar',familiar,familiarBin),[]);
assert.ok(validateSourcePair('evori-familiar',familiar,familiarBin.subarray(0,-1)).length);
const heldNames=Array.from({length:104},(_,i)=>'Bone'+i);
const held={clips:{vandal:{bones:heldNames,spec:{frames:1,duration:1,format:'trs32',bones:[0]}},
  phantom:{bones:heldNames,spec:{frames:1,duration:1,format:'trs32',bones:[0]}}},
  offsets:{'vandal.anim':[0,40],'phantom.anim':[40,40]}};
assert.deepEqual(validateSourcePair('native-held-rifles',held,Buffer.alloc(80)),[]);
assert.ok(validateSourcePair('native-held-rifles',held,Buffer.alloc(79)).length);
const fxMesh={kind:'mesh',offset:0,verts:1,indices:3,spawnOffset:[0,0,0],
  spawnRotation:[0,0,0,1],position:[0,0,0],color:{standard:[1,1,1]},texture:null};
const fxBytes=Buffer.alloc(26);
const naru={sets:{katana:[fxMesh],kunai:[fxMesh],katanaIdle:[fxMesh],kunaiIdle:[fxMesh]}};
const prime={sets:{idle:[fxMesh]}};
const rogue={parts:[fxMesh]};
const plane={...fxMesh,kind:'plane'};
const flame={kind:'flame',noise:'fake.png',layers:[{color:[1,1,1]},{color:[1,1,1]},{color:[1,1,1]}]};
const solarVariant={flames:[plane,flame],muzzle:[{kind:'flash'},{kind:'glow'}],
  tracer:{source:'fixture',lifetime:1,widthCm:1,mult:1,ramp:[[0,0,0,0],[1,1,1,1]]}};
const solar={variants:{'solarstride-vandal-blue':solarVariant,'solarstride-vandal-purple':solarVariant}};
for (const [id,data] of [['naru-kami-fx',naru],['prime-kunai-fx',prime],['rogue-vandal-fx',rogue],
    ['solarstride-fx',solar]]) {
  assert.deepEqual(validateSourcePair(id,data,fxBytes),[]);
  assert.ok(validateSourcePair(id,data,fxBytes.subarray(0,-1)).length,id+' truncated mesh');
  const bad=Buffer.from(fxBytes); bad.writeUInt16LE(1,20);
  assert.ok(validateSourcePair(id,data,bad).some(x=>x.includes('index outside')),id+' out-of-range index');
}
assert.ok(!isKnownAuxiliary('anything-fx'));
assert.ok(validateSourcePair('anything-fx',rogue,fxBytes).length);
const ability={offsets:{'dash.anim':[0,40]},clips:{dash:{frames:1,duration:1,format:'trs32',bones:['Root']}},
  montages:{dash:{length:1,segments:[{clip:'dash'}]}}};
assert.deepEqual(validateSourcePair('fixture-abilities-player-arms',ability,Buffer.alloc(40)),[]);
assert.ok(validateSourcePair('fixture-abilities-player-arms',ability,Buffer.alloc(39)).length);
const badAbility=structuredClone(ability);badAbility.montages.dash.segments[0].clip='missing';
assert.ok(validateSourcePair('fixture-abilities-player-arms',badAbility,Buffer.alloc(40)).length);

// Exercise the real serialized directory, both the legacy raw and current
// multi-block v2 encodings. No payload is an actual game asset.
function wireNumber(n) { const b = Buffer.alloc(8); b.writeBigUInt64LE(BigInt(n)); return b; }
function wireString(s) { const b = Buffer.from(s); return Buffer.concat([wireNumber(b.length), b]); }
function packBytes(version, joint, omitBinary = false, withEquip = false, armId = '') {
  const id = armId || 'fixture';
  const manifest = Buffer.from(JSON.stringify(armId ? armOnly : syntheticManifest(joint)));
  const entries = [['aim-viewmodel/' + id + '.json', manifest]];
  if (!omitBinary) entries.push(['aim-viewmodel/' + id + '.bin', armId
    ? (joint ? outsideJoint : armBytes) : syntheticBin(0, joint)]);
  if (withEquip) entries.push(['aim-viewmodel/fixture.equip.json', Buffer.from(JSON.stringify(quantizedEquip))],
    ['aim-viewmodel/fixture.equip.bin', quantBytes]);
  // Large discarded blob crosses a 4 MiB block boundary before the primary files.
  entries.unshift(['unrelated.dat', Buffer.alloc(4 * 1024 * 1024)]);
  const payload = Buffer.concat([Buffer.alloc(40), wireNumber(entries.length),
    ...entries.flatMap(([n, b]) => [wireString(n), wireNumber(b.length), b]), wireNumber(0)]);
  let stored = payload;
  if (version === 2) {
    const chunks = [];
    for (let i = 0; i < payload.length; i += 4 * 1024 * 1024) {
      const raw = payload.subarray(i, i + 4 * 1024 * 1024);
      const zip = zstdCompressSync(raw);
      const block = zip.length < raw.length ? zip : raw;
      const len = Buffer.alloc(4); len.writeUInt32LE(block.length);
      chunks.push(len, block);
    }
    stored = Buffer.concat(chunks);
  }
  const header = Buffer.alloc(36);
  header.write('AIMVALPK'); header.writeUInt32LE(version, 8);
  header.writeBigUInt64LE(BigInt(stored.length), 20);
  return Buffer.concat([header, ...(version === 2 ? [wireNumber(payload.length)] : []), stored]);
}
const fixtureDir = mkdtempSync(join(tmpdir(), 'aimval-viewmodel-check-'));
try {
  const fixture = join(fixtureDir, 'fixture.pack');
  assert.equal(typeof zstdCompressSync, 'function', 'Node with zstd support is required to test v2 packs');
  for (const version of [1, 2]) {
    writeFileSync(fixture, packBytes(version, 0));
    assert.deepEqual(validatePack(fixture), []);
    writeFileSync(fixture, packBytes(version, 0, false, true));
    assert.deepEqual(validatePack(fixture), []);
    writeFileSync(fixture, packBytes(version, 1));
    assert.match(validatePack(fixture)[0], /bone 1 outside/);
    writeFileSync(fixture, packBytes(version, 0, true));
    assert.match(validatePack(fixture)[0], /missing primary JSON or binary/);
    writeFileSync(fixture, packBytes(version, 0).subarray(0, -1));
    assert.match(validatePack(fixture)[0], /invalid pack length|truncated pack/);
    const armPack = join(fixtureDir, 'fixture-player-arms.pack');
    writeFileSync(armPack, packBytes(version, 0, false, false, 'fixture-player-arms'));
    assert.deepEqual(validatePack(armPack), []);
    writeFileSync(armPack, packBytes(version, 1, false, false, 'fixture-player-arms'));
    assert.match(validatePack(armPack)[0], /bone 1 outside/);
    writeFileSync(armPack, packBytes(version, 0, true, false, 'fixture-player-arms'));
    assert.match(validatePack(armPack)[0], /missing primary JSON or binary/);
    const unknownPack = join(fixtureDir, 'fixture-other.pack');
    writeFileSync(unknownPack, packBytes(version, 0, false, false, 'fixture-other'));
    assert.match(validatePack(unknownPack)[0], /missing primary viewmodel skeleton or offsets/);
  }
} finally { rmSync(fixtureDir, { recursive: true, force: true }); }
if (process.argv.includes('--self-test')) {
  console.log('Viewmodel validator fixture tests passed.');
  process.exit(0);
}
if (process.argv[2] === '--agent-arms') {
  const nativeRoster = readFileSync(join(repo, 'engine/net/include/av/net/duel_agents.hpp'), 'utf8');
  const ids = Array.from(nativeRoster.matchAll(/\{"([a-z]+)", "[^"\n]+"\}/g), match => match[1]);
  const declaredSize = Number(nativeRoster.match(/std::array<DuelAgentInfo, (\d+)>/)?.[1]);
  assert.equal(ids.length, declaredSize, 'all native roster entries must be read');
  const directories = [
    process.env.AIMVAL_PACK_ROOT && join(process.env.AIMVAL_PACK_ROOT, 'viewmodels'),
    join(repo, 'content/viewmodels'),
    join(process.env.AIMVAL_ASSETS || join(repo, 'assets-local'), 'content/viewmodels'),
  ].filter(Boolean);
  const load = id => {
    const file = directories.map(dir => join(dir, id + '.pack')).find(existsSync);
    assert.ok(file, `missing shipped pack ${id}`);
    const blobs = readPackBlobs(file);
    const stem = 'aim-viewmodel/' + id;
    return [JSON.parse(blobs.get(stem + '.json')), blobs.get(stem + '.bin')];
  };
  const weapons = ['default-vandal', 'classic', 'knife'].map(id => [id, load(id)[0].arms.skeleton.names]);
  const errors = [];
  for (const agent of ids) {
    const id = (agent === 'kayo' ? 'kayo-standard' : agent === 'vulcan' ? 'kayo' : agent) + '-player-arms';
    const [manifest, bytes] = load(id);
    for (const [weapon, names] of weapons) {
      for (const error of validateArmPoseMapping(manifest, bytes, names, id))
        errors.push(`${agent} with ${weapon}: ${error}`);
    }
  }
  assert.deepEqual(errors, []);
  console.log(`Checked ${ids.length} roster arm packs against ${weapons.length} weapon rigs.`);
  process.exit(0);
}

// Explicit targets are the installed-stage gate, independent of local source
// exports. The default scan still checks both source pairs and discovered packs.
const explicitTargets = process.argv.length > 2;
const targets = process.argv.slice(2).map(path => resolve(path));
if (!targets.length) {
  for (const folder of [join(repo, 'content/viewmodels'), join(repo, 'assets-local/content/viewmodels'),
       join(repo, 'assets-local/packs/viewmodels'),
       ...(process.env.AIMVAL_PACK_ROOT ? [join(process.env.AIMVAL_PACK_ROOT, 'viewmodels')] : []),
       ...(process.env.AIMVAL_ASSETS ? ['content/viewmodels', 'packs/viewmodels'].map(p => join(process.env.AIMVAL_ASSETS, p)) : [])]) {
    const path = resolve(folder);
    if (existsSync(path) && !targets.includes(path)) targets.push(path);
  }
}

const problems = [];
let checked = 0;
let packs = 0;
for (const target of targets) {
  if (!existsSync(target)) {
    problems.push(`${target}: missing`);
    continue;
  }
  const files = statSync(target).isDirectory()
    ? readdirSync(target).filter(file => file.endsWith('.pack')).map(file => join(target, file))
    : [target];
  if (explicitTargets && !files.some(file => file.endsWith('.pack'))) {
    problems.push(`${target}: no .pack files`);
  }
  for (const file of files) {
    if (!file.endsWith('.pack')) continue;
    packs++;
    for (const problem of validatePack(file)) problems.push(`${file}: ${problem}`);
  }
}

// The source pairs are what the importer writes before aimval_import packs them.
// Source manifests may deliberately borrow a shared-family binary; validate
// that exact binary against the chroma rig rather than skipping it.
const sources = explicitTargets ? [] : [join(repo, 'assets-local/aim-viewmodel'),
  ...(process.env.AIMVAL_ASSETS ? [join(process.env.AIMVAL_ASSETS, 'aim-viewmodel')] : [])];
const upstream = process.env.AIMVAL_UPSTREAM || join(repo,'.upstream/open-aim');
const fallbackDirs = [join(repo,'private/data/overrides/aim-viewmodel'),
  join(repo,'data/overrides/aim-viewmodel'),
  join(process.env.AIMVAL_ASSETS || join(repo,'assets-local'),'aim-viewmodel'),
  ...['app/site','base','app'].map(dir => join(upstream,dir,'aim-viewmodel'))];
const regular = path => existsSync(path) && statSync(path).isFile();
for (const source of new Set(sources.map(p => resolve(p)))) if (existsSync(source)) {
  for (const file of readdirSync(source).filter(name => name.endsWith('.json'))) {
    if (file.includes('.equip') || file.includes('.vfx')) continue;
    const manifest = JSON.parse(readFileSync(join(source, file), 'utf8'));
    const id = file.slice(0, -5);
    if (!isPlayerArms(id) && !isKnownAuxiliary(id) && (!manifest.offsets || !manifest.arms?.skeleton || !manifest.gun?.skeleton)) continue;
    const findBin = stem => [source, ...fallbackDirs].map(dir => join(dir, stem + '.bin')).find(regular);
    const bin = findBin(id) ?? (sharedStem(id) !== id ? findBin(sharedStem(id)) : undefined);
    if (!bin) { problems.push(`${join(source,file)}: missing binary (including shared family)`); continue; }
    checked++;
    for (const problem of validateSourcePair(id, manifest, readFileSync(bin))) {
      problems.push(`${join(source,file)}: ${problem}`);
    }
  }
}

if (problems.length) {
  console.error(problems.join('\n'));
  process.exit(1);
}
if (!packs && !checked) {
  console.log('Skipped viewmodel pack check: no local packs or source pairs; no asset acceptance.');
  process.exit(77);
}
console.log(`Viewmodel packs consistent: ${packs} packs, ${checked} source pairs.`);
