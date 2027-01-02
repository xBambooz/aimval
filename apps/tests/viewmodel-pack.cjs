'use strict';
// Validates a viewmodel manifest against its binary the same way the native loader reads it
// (engine/render/viewmodel/viewmodel.cpp, mesh() and read_clip()) and the same way the
// game's skin importers write it. A pack whose mesh joints or clip bones point outside its
// skeleton makes the client exit with "Viewmodel mesh bone outside rig" / "clip bone outside
// rig", so the importer calls this before it writes files and the pack test calls it on the
// built packs.
const fs = require('node:fs');

const MESH_PARTS = ['arms', 'gun', 'magazine', 'magazineSpare', 'redDot', 'scope', 'silencer',
  'bullets', 'scopeGlass'];
const VERTEX_BYTES = 3 * 4 + 3 * 4 + 2 * 4 + 4 + 4;

function section(manifest, bin, key, problems) {
  const range = manifest.offsets?.[key];
  if (!Array.isArray(range) || range.length !== 2) {
    problems.push(`${key}: missing binary range`);
    return null;
  }
  const [at, size] = range;
  if (!Number.isInteger(at) || !Number.isInteger(size) || at < 0 || size < 0 ||
      at + size > bin.length) {
    problems.push(`${key}: range ${at}+${size} exceeds ${bin.length} bytes`);
    return null;
  }
  return { at, size };
}

function skeletonProblems(skeleton, label) {
  const problems = [];
  if (!skeleton || !Array.isArray(skeleton.names) || !Array.isArray(skeleton.parents) ||
      !Array.isArray(skeleton.t) || !Array.isArray(skeleton.q)) {
    problems.push(`${label}: missing skeleton names/parents/t/q`);
    return { problems, bones: 0 };
  }
  const bones = skeleton.names.length;
  if (!bones || bones > 256 || skeleton.parents.length !== bones || skeleton.t.length !== bones * 3 ||
      skeleton.q.length !== bones * 4) {
    problems.push(`${label}: skeleton arrays do not match ${bones} bones`);
  }
  for (let i = 0; i < bones; i++) {
    const parent = skeleton.parents[i];
    if (!Number.isInteger(parent) || parent < -1 || parent >= i) {
      problems.push(`${label}: bone ${i} parent ${parent} must precede it`);
    }
  }
  return { problems, bones, names: skeleton.names };
}

function meshProblems(manifest, bin, part, bones, problems, nativeArms = false) {
  const spec = manifest[part];
  if (!spec || typeof spec !== 'object' || !Number.isInteger(spec.verts)) {
    problems.push(`${part}: missing mesh metadata`); return;
  }
  const verts = spec.verts;
  const tris = spec.tris;
  if (verts <= 0 || verts > 65536 || !Number.isInteger(tris) || tris < 0 ||
      (nativeArms && (tris === 0 || tris > Math.floor(0xffffffff / 6)))) {
    problems.push(`${part}: invalid mesh size ${verts} vertices / ${tris} triangles`);
    return;
  }
  const range = section(manifest, bin, part + '.mesh', problems);
  if (!range) return;
  const needed = verts * VERTEX_BYTES + tris * 6;
  if (!Number.isSafeInteger(needed) || range.size < needed) {
    problems.push(`${part}: mesh section ${range.size} bytes, needs ${needed}`);
    return;
  }
  const jointAt = range.at + verts * 32;
  const weightAt = range.at + verts * 36;
  let firstBad = null;
  let count = 0;
  for (let v = 0; v < verts; v++) {
    for (let slot = 0; slot < 4; slot++) {
      if (!bin[weightAt + v * 4 + slot]) continue;
      const bone = bin[jointAt + v * 4 + slot];
      if (bone >= bones) {
        count++;
        firstBad ??= { v, slot, bone };
      }
    }
  }
  if (count) {
    problems.push(`${part}: ${count} weighted vertices use bone ${firstBad.bone} outside the ` +
      `${bones}-bone skeleton (first at vertex ${firstBad.v} slot ${firstBad.slot})`);
  }
  if (nativeArms) {
    // mesh() also rejects empty/out-of-range index buffers, invalid tangents
    // and truncated optional UV1. The arms-only consumer uses that same mesh().
    const indexAt = range.at + verts * VERTEX_BYTES;
    for (let i = 0; i < tris * 3; i++) {
      if (bin.readUInt16LE(indexAt + i * 2) >= verts) {
        problems.push(`${part}: mesh index ${i} outside the ${verts}-vertex mesh`);
        break;
      }
    }
    if (Object.hasOwn(spec, 'tangentOffset')) {
      const at = spec.tangentOffset;
      if (!Number.isSafeInteger(at) || at < 0 || at > bin.length || verts * 16 > bin.length - at)
        problems.push(`${part}: invalid tangent range`);
    }
    if (Object.hasOwn(manifest.offsets, part + '.uv1')) {
      const uv1 = section(manifest, bin, part + '.uv1', problems);
      if (uv1 && uv1.size < verts * 8) problems.push(`${part}: truncated UV1 range`);
    }
  }
}

function clipProblems(manifest, bin, key, spec, bones, names, problems, required = false) {
  if (!spec || typeof spec !== 'object' || !Array.isArray(spec.bones)) {
    problems.push(`${key}: missing clip bone array`);
    return;
  }
  if (!spec.bones.length) {
    if (required) problems.push(`${key}: empty clip bone array`);
    return;
  }
  if (!Number.isInteger(spec.frames) || spec.frames <= 0) {
    problems.push(`${key}: invalid frame count`);
    return;
  }
  if (!bones) {
    problems.push(`${key}: missing ${spec.rig ?? 'skeleton'} skeleton for the clip`);
    return;
  }
  const indices = [];
  for (const bone of spec.bones) {
    let index = -1;
    if (typeof bone === 'string') index = names ? names.indexOf(bone) : -1;
    else if (Number.isInteger(bone)) index = bone;
    else { problems.push(`${key}: invalid clip bone ${JSON.stringify(bone)}`); return; }
    if (index < -1 || index >= bones) {
      problems.push(`${key}: clip bone ${JSON.stringify(bone)} outside the ${bones}-bone rig`);
      return;
    }
    indices.push(index);
  }
  const stride = spec.format === 'trs32' ? 10 : 7;
  const range = section(manifest, bin, key + '.anim', problems);
  if (!range) return;
  const needed = spec.frames * indices.length * stride * 4;
  if (!Number.isSafeInteger(needed) || range.size < needed) {
    problems.push(`${key}: clip section ${range.size} bytes, needs ${needed}`);
  }
}

// Returns a list of human readable problems. An empty list means the loader accepts the pair.
function validatePair(manifest, bin) {
  const problems = [];
  const arms = skeletonProblems(manifest.arms?.skeleton, 'arms');
  const gun = skeletonProblems(manifest.gun?.skeleton, 'gun');
  problems.push(...arms.problems, ...gun.problems);
  for (const part of MESH_PARTS) {
    const rig = part === 'arms' ? arms : gun;
    if (part === 'arms' || part === 'gun' || (manifest[part] && manifest.offsets?.[part + '.mesh'])) {
      meshProblems(manifest, bin, part, rig.bones, problems);
    }
  }
  if (manifest.anims && typeof manifest.anims === 'object') {
    for (const [key, spec] of Object.entries(manifest.anims)) {
      const rig = (spec?.rig ?? (key.startsWith('arms') ? 'arms' : 'gun')) === 'arms' ? arms : gun;
      clipProblems(manifest, bin, key, spec, rig.bones, rig.names, problems);
    }
  }
  if (Number.isInteger(manifest.gun?.tangentOffset)) {
    const at = manifest.gun.tangentOffset;
    const needed = manifest.gun.verts * 16;
    if (at + needed > bin.length) {
      problems.push(`gun.tangents: offset ${at} + ${needed} exceeds ${bin.length} bytes`);
    }
  }
  return problems;
}

// Only the explicit native *-player-arms layout is arms-only. The loader
// (engine/render/viewmodel/viewmodel.cpp::load_kayo_arms) requires the named
// primary JSON/bin, arms.skeleton and arms.mesh, but does not read a gun rig.
// Do not apply this exception to arbitrary auxiliaries or regular skins.
function isPlayerArms(id) {
  return id.endsWith('-player-arms') && !id.endsWith('-abilities-player-arms');
}
// Match vm::implicit_legacy_arm_mesh for absent offsets only; never
// repair explicit malformed ranges or a non-contiguous/trailing payload.
function normalizePlayerArms(id, manifest, bin) {
  const spec = manifest?.arms;
  if (!spec || Object.hasOwn(manifest, 'offsets') ||
      Object.hasOwn(spec, 'tangentOffset')) return manifest;
  const {verts,tris} = spec;
  const known = (id === 'chamber-player-arms' && verts === 9159 && tris === 14822) ||
    (id === 'jett-player-arms' && verts === 11178 && tris === 17116) ||
    (id === 'neon-player-arms' && verts === 6246 && tris === 10818);
  if (!known || bin.length !== verts * 40 + tris * 6) return manifest;
  return {...manifest, offsets:{'arms.mesh':[0,bin.length]}};
}
function validatePlayerArms(manifest, bin, id = '') {
  manifest = normalizePlayerArms(id, manifest, bin);
  const problems = [];
  const skeleton = manifest?.arms?.skeleton;
  const arms = skeletonProblems(skeleton, 'arms');
  problems.push(...arms.problems);
  if (Array.isArray(skeleton?.names) && skeleton.names.some(name => typeof name !== 'string'))
    problems.push('arms: skeleton names must be strings');
  for (const key of ['t', 'q']) {
    if (Array.isArray(skeleton?.[key]) && skeleton[key].some(value => !Number.isFinite(value)))
      problems.push('arms: non-finite or non-numeric skeleton ' + key);
  }
  if (!manifest?.offsets || typeof manifest.offsets !== 'object' || Array.isArray(manifest.offsets))
    problems.push('arms: missing mesh offsets');
  else meshProblems(manifest, bin, 'arms', arms.bones, problems, true);
  return problems;
}

function validateArmPoseMapping(manifest, bin, sourceNames, id) {
  const errors = validatePlayerArms(manifest, bin, id);
  if (errors.length) return errors;
  const normalized = normalizePlayerArms(id, manifest, bin);
  const { verts, skeleton } = normalized.arms;
  const [offset] = normalized.offsets['arms.mesh'];
  const animated = new Set(sourceNames);
  // Accessory bones can keep their local pose and inherit their animated parent's world pose.
  const posed = new Array(skeleton.names.length);
  for (const [index, name] of skeleton.names.entries()) {
    posed[index] = animated.has(name) || posed[skeleton.parents[index]] === true;
  }
  for (let vertex = 0; vertex < verts; vertex++) {
    for (let axis = 0; axis < 3; axis++) {
      if (!Number.isFinite(bin.readFloatLE(offset + vertex * 12 + axis * 4))) {
        return [`arms: vertex ${vertex} has a non-finite bind position`];
      }
    }
    let weighted = false;
    for (let slot = 0; slot < 4; slot++) {
      if (bin[offset + verts * 36 + vertex * 4 + slot] === 0) continue;
      weighted = true;
      const bone = bin[offset + verts * 32 + vertex * 4 + slot];
      if (!posed[bone]) return [`arms: vertex ${vertex} uses unposed bone ${skeleton.names[bone]}`];
    }
    if (!weighted) return [`arms: vertex ${vertex} has no skin weights`];
  }
  return [];
}

// Equip uses read_packed_clip (engine/render/viewmodel/fpgraph.cpp), unlike
// the primary manifest's read_clip. Non-trs32 tracks are name-indexed int16
// animated transforms, separate float32 held transforms and optional vec3
// float32 scales. Unknown names intentionally resolve to -1 in the native rig.
function packedEquipProblems(manifest, bin, key, spec, bones, names, problems) {
  if (!spec || typeof spec !== 'object' || Array.isArray(spec)) {
    problems.push(`${key}: invalid equip track`); return;
  }
  if (spec.format === 'trs32') {
    clipProblems(manifest, bin, key, spec, bones, names, problems, true);
    return;
  }
  if (!Number.isSafeInteger(spec.frames) || spec.frames <= 0) {
    problems.push(`${key}: invalid frame count`); return;
  }
  if (!bones) { problems.push(`${key}: missing rig for equip`); return; }
  if (![manifest.tScale, manifest.qScale].every(x => Number.isFinite(x) && x > 0)) {
    problems.push(`${key}: invalid quantized equip scales`); return;
  }
  const boneArray = (value, label) => {
    if (!Array.isArray(value) || value.some(bone => typeof bone !== 'string')) {
      problems.push(`${key}.${label}: expected named bone array`); return null;
    }
    return value;
  };
  const animated = boneArray(spec.bones, 'bones');
  const held = boneArray(spec.hold, 'hold');
  const scaled = boneArray(spec.scaleBones ?? [], 'scaleBones');
  if (!animated || !held || !scaled) return;
  const check = (suffix, needed) => {
    const label = key + '.' + suffix;
    const range = section(manifest, bin, label, problems);
    if (!range) return null;
    if (!Number.isSafeInteger(needed) || range.size < needed) {
      problems.push(`${label}: packed track section ${range.size} bytes, needs ${needed}`);
      return null;
    }
    return range;
  };
  // The native reader requires both ranges even when one track is empty.
  check('anim', spec.frames * animated.length * 7 * 2);
  check('hold', held.length * 7 * 4);
  if (scaled.length) {
    const needed = spec.frames * scaled.length * 3 * 4;
    const range = check('scale', needed);
    if (range) {
      for (let at = range.at; at < range.at + needed; at += 4) {
        if (!Number.isFinite(bin.readFloatLE(at))) {
          problems.push(`${key}.scale: non-finite packed scale frame`); break;
        }
      }
    }
  }
}

function validateEquip(manifest, bin, armsBones, gunBones, armsNames = null, gunNames = null) {
  const problems = [];
  for (const [key, bones, names] of [['arms', armsBones, armsNames], ['gun', gunBones, gunNames]]) {
    if (Object.hasOwn(manifest, key)) packedEquipProblems(manifest, bin, key, manifest[key], bones, names, problems);
  }
  return problems;
}

function isAbilityPack(id) {
  return id.endsWith('-abilities-player-arms');
}
const record = value => value !== null && typeof value === 'object' && !Array.isArray(value);

// viewmodel_ability.inc::ability_set reads these as montage/clip packs, with
// optional prop geometry, not as weapons. Hand clips use the active runtime
// hand rig, which is not embedded here; named references resolve to -1 when
// absent natively. Reject numeric hand indices when no rig is available,
// rather than pretending we know the target rig.
function validateAbilityPack(manifest, bin) {
  const problems = [];
  if (!record(manifest) || !record(manifest.offsets) || !record(manifest.montages) ||
      !Object.keys(manifest.montages).length || !record(manifest.clips)) {
    return ['ability: missing montages, clips or offsets'];
  }
  let propRig = null;
  if (Object.hasOwn(manifest, 'prop')) {
    const prop = manifest.prop;
    if (!record(prop) || typeof prop.socket !== 'string' || !Array.isArray(prop.rotation) ||
        prop.rotation.length !== 4 || !prop.rotation.every(Number.isFinite)) {
      problems.push('ability: invalid prop socket/rotation');
    } else {
      propRig = skeletonProblems(prop.skeleton, 'prop');
      problems.push(...propRig.problems);
      meshProblems(manifest, bin, 'prop', propRig.bones, problems, true);
    }
  }
  const checked = new Set();
  const segments = (list, key, prop) => {
    if (!Array.isArray(list)) { problems.push(key + ': missing segment array'); return; }
    for (const segment of list) {
      if (!record(segment) || typeof segment.clip !== 'string' || !segment.clip ||
          ['start','from','to','rate'].some(field =>
            Object.hasOwn(segment, field) && !Number.isFinite(segment[field]))) {
        problems.push(key + ': invalid segment'); continue;
      }
      const name = segment.clip;
      const spec = manifest.clips[name];
      if (!Object.hasOwn(manifest.clips, name) || !record(spec) || !Number.isFinite(spec.duration)) {
        problems.push(key + ': missing clip or duration: ' + name); continue;
      }
      const marker = (prop ? 'prop:' : 'hands:') + name;
      if (checked.has(marker)) continue;
      checked.add(marker);
      if (prop && propRig) {
        packedEquipProblems(manifest, bin, name, spec, propRig.bones, propRig.names, problems);
      } else {
        if (!Array.isArray(spec.bones) || spec.bones.some(bone => typeof bone !== 'string')) {
          problems.push(name + ': standalone ability track requires named hand bones'); continue;
        }
        // All names are resolved by the actual hands rig at runtime; this
        // validates the serialized shape/ranges without asserting bone identity.
        packedEquipProblems(manifest, bin, name, spec, 1, [], problems);
      }
    }
  };
  for (const [name, montage] of Object.entries(manifest.montages)) {
    if (!record(montage) || !Number.isFinite(montage.length)) {
      problems.push(name + ': invalid ability montage length'); continue;
    }
    segments(montage.segments, name, false);
    if (Object.hasOwn(montage, 'prop')) segments(montage.prop, name + '.prop', true);
  }
  if (!checked.size) problems.push('ability: no referenced tracks');
  return problems;
}

const ARM_ANIMATION_PACKS = new Map([
  ['jett-kit',['dashN','dashS','dashE','dashW','smokeIntro','smokeLoop','smokeOutro','updraft']],
  ['blackmarket-butterfly-jett-kit',['dashN','dashS','dashE','dashW','smokeIntro','smokeLoop','smokeOutro','updraft']],
  ['jett',['dashN','dashS','dashE','dashW','smokeIntro','smokeLoop','smokeOutro']],
  ['blackmarket-butterfly-jett',['dashN','dashS','dashE','dashW','smokeIntro','smokeLoop','smokeOutro']],
  ['neon-kit',['equip','idle','walk','jump','land','crouchIn','sprintAdd']]
]);
const AUXILIARY_IDS = new Set([
  'native-held-rifles','evori-familiar','naru-kami-fx','prime-kunai-fx','rogue-vandal-fx','solarstride-fx'
]);
function isKnownAuxiliary(id) { return ARM_ANIMATION_PACKS.has(id) || AUXILIARY_IDS.has(id) || isAbilityPack(id); }

function validateArmAnimationPack(id, manifest, bin) {
  const problems = validatePlayerArms(manifest, bin);
  if (!record(manifest?.anims)) return [...problems, 'arm animation: missing anims'];
  for (const name of ARM_ANIMATION_PACKS.get(id)) {
    if (!Object.hasOwn(manifest.anims, name)) problems.push('arm animation: missing ' + name);
  }
  const names = manifest.arms?.skeleton?.names;
  if (!Array.isArray(names)) return problems;
  for (const [name, spec] of Object.entries(manifest.anims))
    clipProblems(manifest, bin, name, spec, names.length, names, problems, true);
  return problems;
}
const finiteArray = (value, n) => Array.isArray(value) && value.length === n && value.every(Number.isFinite);
const colors = value => record(value) && Object.keys(value).length > 0 &&
  Object.values(value).every(x => finiteArray(x, 3));

// FX audio/texture delivery is a separate gate. The native mesh consumers
// (skin_fx.cpp and naru_kami_fx.cpp) read contiguous positions/UVs then u16
// indices. Validate the entire actual range before inspecting every index.
function validateFxMesh(spec, bin, label, problems) {
  const {offset,verts,indices} = spec;
  const bytes = verts * 20 + indices * 2;
  if (!Number.isSafeInteger(offset) || offset < 0 || !Number.isSafeInteger(verts) ||
      verts < 1 || verts > 65536 || !Number.isSafeInteger(indices) || indices < 1 ||
      !Number.isSafeInteger(bytes) || offset > bin.length || bytes > bin.length - offset) {
    problems.push(label + ': invalid FX mesh range'); return;
  }
  const indexAt = offset + verts * 20;
  for (let i = 0; i < indices; i++) {
    if (bin.readUInt16LE(indexAt + i * 2) >= verts) {
      problems.push(label + ': FX index outside mesh'); break;
    }
  }
}
function validateSetFx(id, manifest, bin) {
  const problems = [];
  const sets = id === 'naru-kami-fx' ? ['katana','kunai','katanaIdle','kunaiIdle'] : ['idle'];
  if (!record(manifest?.sets)) return ['FX: missing sets'];
  for (const key of sets) {
    const parts = manifest.sets[key];
    if (!Array.isArray(parts) || !parts.length) { problems.push('FX: missing set ' + key); continue; }
    for (let i = 0; i < parts.length; i++) {
      const p = parts[i], label = key + '[' + i + ']';
      if (!record(p) || !['mesh','sprite'].includes(p.kind) ||
          !finiteArray(p.spawnOffset, 3) || !finiteArray(p.spawnRotation, 4) ||
          !finiteArray(p.position, 3) || !colors(p.color)) {
        problems.push(label + ': invalid FX part metadata'); continue;
      }
      if (p.kind === 'mesh') validateFxMesh(p, bin, label, problems);
      else if (!finiteArray(p.size, 2)) problems.push(label + ': missing sprite size');
    }
  }
  return problems;
}
function validateRogueFx(manifest, bin) {
  const problems = [];
  if (!Array.isArray(manifest?.parts) || !manifest.parts.length) return ['Rogue FX: missing parts'];
  for (let i = 0; i < manifest.parts.length; i++) {
    const p = manifest.parts[i], label = 'parts[' + i + ']';
    if (!record(p) || !['mesh','sprite'].includes(p.kind) || !colors(p.color) ||
        !Object.hasOwn(p, 'texture') || !(p.texture === null || typeof p.texture === 'string')) {
      problems.push(label + ': invalid Rogue FX part'); continue;
    }
    if (p.kind === 'mesh') validateFxMesh(p, bin, label, problems);
    else if (!finiteArray(p.position, 3) || !finiteArray(p.size, 2))
      problems.push(label + ': invalid Rogue FX sprite');
  }
  return problems;
}
function validateSolarFx(manifest, bin) {
  const problems = [];
  if (!record(manifest?.variants)) return ['Solar FX: missing variants'];
  for (const variant of ['solarstride-vandal-blue','solarstride-vandal-purple']) {
    const flames = manifest.variants[variant]?.flames;
    if (!Array.isArray(flames) || !flames.length) { problems.push(variant + ': missing flames'); continue; }
    let plane = false, flame = false;
    for (let i = 0; i < flames.length; i++) {
      const p = flames[i], label = variant + '.flames[' + i + ']';
      if (!record(p) || !['plane','sprite','flame'].includes(p.kind)) {
        problems.push(label + ': invalid flame'); continue;
      }
      if (p.kind === 'plane') plane = true;
      // The plane is the native SkinFx consumer. Other exported mesh
      // entries use the same explicit offset/verts/indices sidecar table;
      // validate their bounds too, without claiming that they are rendered.
      if (p.kind === 'plane' || Number.isInteger(p.offset) || Object.hasOwn(p,'verts') ||
          Object.hasOwn(p,'indices')) validateFxMesh(p, bin, label, problems);
      if (p.kind === 'flame') {
        // Native currently uses the first flame's noise and selected color.
        if (!flame && (typeof p.noise !== 'string' || !Array.isArray(p.layers) ||
            !finiteArray(p.layers[variant.endsWith('-blue') ? 0 : 2]?.color,3)))
          problems.push(label + ': invalid flame layer metadata');
        flame = true;
        if (!Array.isArray(p.layers) || !p.layers.every(layer => record(layer) &&
            finiteArray(layer.color,3))) problems.push(label + ': malformed flame layers');
      }
    }
    if (!plane || !flame) problems.push(variant + ': missing plane or flame');
    // Muzzle and tracer are present in the released auxiliary export but not
    // consumed by this SkinFx path. Check structural data, not rendering.
    const {muzzle,tracer} = manifest.variants[variant];
    if (!Array.isArray(muzzle) || !muzzle.length ||
        muzzle.some(p => !record(p) || !['flash','glow'].includes(p.kind)) ||
        !muzzle.some(p=>p.kind==='flash') || !muzzle.some(p=>p.kind==='glow'))
      problems.push(variant + ': malformed muzzle table');
    if (!record(tracer) || typeof tracer.source !== 'string' ||
        !Number.isFinite(tracer.lifetime) || tracer.lifetime <= 0 ||
        !Number.isFinite(tracer.widthCm) || tracer.widthCm <= 0 ||
        !(Number.isFinite(tracer.mult) || (Array.isArray(tracer.mult) && tracer.mult.every(Number.isFinite))) ||
        !Array.isArray(tracer.ramp) || !tracer.ramp.length ||
        !tracer.ramp.every(row => Number.isFinite(row) || (Array.isArray(row) && row.length && row.every(Number.isFinite))))
      problems.push(variant + ': malformed tracer metadata');
  }
  return problems;
}

function validateFamiliar(manifest, bin) {
  const problems = [];
  if (!record(manifest?.mesh) || !record(manifest?.offsets) || !record(manifest?.clips) ||
      (!record(manifest.mount) && !Array.isArray(manifest.mount) && typeof manifest.mount !== 'string') ||
      (!record(manifest.materials) && !Array.isArray(manifest.materials)))
    return ['familiar: missing mesh, offsets, clips, mount or materials'];
  const rig = skeletonProblems(manifest.skeleton, 'familiar');
  problems.push(...rig.problems);
  const meshManifest = {...manifest, offsets:{...manifest.offsets,'mesh.mesh':manifest.offsets.mesh}};
  meshProblems(meshManifest, bin, 'mesh', rig.bones, problems, true);
  for (const name of ['reload','inspect']) {
    const spec = manifest.clips[name];
    clipProblems(manifest, bin, name, spec?.spec ?? spec, rig.bones, rig.names, problems, true);
  }
  return problems;
}

function validateNativeHeld(manifest, bin) {
  const problems = [];
  if (!record(manifest?.clips) || !record(manifest?.offsets)) return ['native held: missing clips or offsets'];
  for (const name of ['vandal','phantom']) {
    const entry = manifest.clips[name];
    const spec = entry?.spec ?? entry;
    if (!record(spec) || !Array.isArray(entry?.bones) || entry.bones.length !== 104 ||
        entry.bones.some(bone => typeof bone !== 'string')) {
      problems.push(name + ': missing native held clip/bone table'); continue;
    }
    // The export supplies its own 104-name rig correspondence table. Check
    // numeric indices against it; native consumption uses the actual arm rig.
    clipProblems(manifest, bin, name, spec, entry.bones.length, entry.bones, problems, true);
  }
  return problems;
}

function validateKnownAuxiliary(id, manifest, bin) {
  if (isAbilityPack(id)) return validateAbilityPack(manifest, bin);
  if (ARM_ANIMATION_PACKS.has(id)) return validateArmAnimationPack(id, manifest, bin);
  if (id === 'native-held-rifles') return validateNativeHeld(manifest, bin);
  if (id === 'evori-familiar') return validateFamiliar(manifest, bin);
  if (id === 'naru-kami-fx' || id === 'prime-kunai-fx') return validateSetFx(id, manifest, bin);
  if (id === 'rogue-vandal-fx') return validateRogueFx(manifest, bin);
  if (id === 'solarstride-fx') return validateSolarFx(manifest, bin);
  return null;
}

// Read the actual serial format (rust/av_pack/src/pack.rs and blocks.rs).
// This verifies structure/ranges, not the native XXH3 checksum. The native pack
// reader remains the checksum and resource acceptance gate.
function readPackBlobs(file) {
  const fd = fs.openSync(file, 'r');
  try {
    const fileSize = fs.fstatSync(fd).size;
    let at = 0;
    function read(n) {
      if (!Number.isSafeInteger(n) || n < 0 || n > fileSize - at)
        throw new Error('truncated pack');
      const bytes = Buffer.alloc(n);
      if (fs.readSync(fd, bytes, 0, n, at) !== n) throw new Error('truncated pack');
      at += n;
      return bytes;
    }
    function number(bytes) {
      const n = Number(bytes.readBigUInt64LE());
      if (!Number.isSafeInteger(n)) throw new Error('pack length exceeds safe range');
      return n;
    }
    const h = read(36);
    const version = h.readUInt32LE(8);
    if (h.toString('ascii', 0, 8) !== 'AIMVALPK' || ![1, 2].includes(version))
      throw new Error('unsupported pack');
    const stored = number(h.subarray(20, 28));
    const size = version === 2 ? number(read(8)) : stored;
    if (stored !== fileSize - at || size < 56) throw new Error('invalid pack length');
    const BLOCK = 4 * 1024 * 1024;
    let pos = 0, block = null, offset = 0;
    function nextBlock() {
      const expected = Math.min(BLOCK, size - pos);
      const n = read(4).readUInt32LE();
      if (!n || n > expected) throw new Error('invalid pack block length');
      const b = read(n);
      if (n === expected) return b;
      const decompress = require('node:zlib').zstdDecompressSync;
      if (!decompress) throw new Error('Node with zstd support is required for compressed v2 packs');
      const decoded = decompress(b, {maxOutputLength: expected});
      if (decoded.length !== expected) throw new Error('invalid decoded block length');
      return decoded;
    }
    function take(n, discard = false) {
      if (!Number.isSafeInteger(n) || n < 0 || n > size - pos)
        throw new Error('invalid decoded pack range');
      if (version === 1) {
        pos += n;
        if (discard) { at += n; return; }
        return read(n);
      }
      const out = discard ? null : Buffer.alloc(n);
      let written = 0;
      while (written < n) {
        if (!block || offset === block.length) {
          block = nextBlock();
          offset = 0;
        }
        const amount = Math.min(n - written, block.length - offset);
        if (out) block.copy(out, written, offset, offset + amount);
        pos += amount;
        offset += amount;
        written += amount;
      }
      return out;
    }
    const u64 = () => number(take(8));
    const name = () => {
      const n = u64();
      if (!n || n > 4096) throw new Error('invalid pack name length');
      return take(n).toString('utf8');
    };
    if (take(40).some(Boolean)) throw new Error('unexpected scene in viewmodel pack');
    const blobs = new Map();
    const count = u64();
    if (count > Math.floor((size - pos) / 16)) throw new Error('invalid blob count');
    for (let i = 0; i < count; i++) {
      const key = name();
      const length = u64();
      if (/^aim-viewmodel\/[a-z0-9._-]+\.(json|bin)$/.test(key)) {
        if (blobs.has(key)) throw new Error('duplicate viewmodel blob: ' + key);
        // Avoid unbounded allocations on malformed input; native acceptance
        // remains required for packs above this generous per-blob limit.
        if (length > 512 * 1024 * 1024) throw new Error('viewmodel blob exceeds checker limit');
        blobs.set(key, take(length));
      } else take(length, true);
    }
    const images = u64();
    if (images > Math.floor((size - pos) / 18)) throw new Error('invalid image count');
    for (let i = 0; i < images; i++) {
      name();
      take(2, true); // format + sRGB
      const mips = u64();
      if (mips > Math.floor((size - pos) / 16)) throw new Error('invalid mip count');
      for (let j = 0; j < mips; j++) {
        take(8, true); // width + height
        take(u64(), true);
      }
    }
    if (pos !== size || at !== fileSize) throw new Error('extra pack data');
    return blobs;
  } finally {
    fs.closeSync(fd);
  }
}

// The Sigil green and purple-red packs from f74986c omit the gun tangent and aura blocks the
// manifest lists. The loader shifts every section after the arms mesh back in memory; mirror
// that here so the test validates the layout the client actually reads.
function repairLegacySigil(id, manifest, bin) {
  if (bin.length !== 1205380 || (id !== 'vct-2026-sigil-green' &&
      id !== 'vct-2026-sigil-purple-red')) {
    return manifest;
  }
  const copy = JSON.parse(JSON.stringify(manifest));
  const offsets = copy.offsets;
  const armsStart = offsets['arms.mesh'][0];
  const omitted = offsets['gun.tangents'][1] + offsets['gunAura.mesh'][1];
  delete offsets['gun.tangents'];
  delete offsets['gunAura.mesh'];
  delete copy.gun.tangentOffset;
  for (const key of Object.keys(offsets)) {
    if (offsets[key][0] >= armsStart) offsets[key][0] -= omitted;
  }
  return copy;
}

function validatePack(file) {
  try {
    const blobs = readPackBlobs(file);
    const id = require('node:path').basename(file, '.pack');
    const stem = 'aim-viewmodel/' + id;
    const bytes = blobs.get(stem + '.json');
    const bin = blobs.get(stem + '.bin');
    if (!bytes || !bin) return [id + ': missing primary JSON or binary'];
    const manifest = JSON.parse(bytes.toString('utf8'));
    const auxiliary = validateKnownAuxiliary(id, manifest, bin);
    if (auxiliary !== null) return auxiliary;
    if (isPlayerArms(id)) return validatePlayerArms(manifest, bin, id);
    if (!manifest.offsets || !manifest.arms?.skeleton || !manifest.gun?.skeleton)
      return [id + ': missing primary viewmodel skeleton or offsets'];
    const data = repairLegacySigil(id, manifest, bin);
    const problems = validatePair(data, bin);
    for (const [key, bytes] of blobs) {
      if (!key.endsWith('.equip.json')) continue;
      const equipBin = blobs.get(key.slice(0, -5) + '.bin');
      if (!equipBin) { problems.push(key + ': missing equip binary'); continue; }
      problems.push(...validateEquip(JSON.parse(bytes.toString('utf8')), equipBin,
        data.arms.skeleton.names.length, data.gun.skeleton.names.length,
        data.arms.skeleton.names, data.gun.skeleton.names).map(p => key + ': ' + p));
    }
    return problems;
  } catch (error) {
    return [error.message];
  }
}

function validateSourcePair(id, manifest, bin) {
  const auxiliary = validateKnownAuxiliary(id, manifest, bin);
  if (auxiliary !== null) return auxiliary;
  if (isPlayerArms(id)) return validatePlayerArms(manifest, bin, id);
  return validatePair(repairLegacySigil(id, manifest, bin), bin);
}

// Keep in sync with engine/core/include/av/core/skin_family.hpp::shared_stem.
// Source chromas intentionally borrow exactly this binary if their own is absent.
function sharedStem(id) {
  for (const family of ['mystbloom-phantom', 'phaseguard-splitter', 'naru-kami', 'prime-kunai',
    'vct-2025-karambit', 'vct-2026-sigil']) if (id.startsWith(family)) return family;
  if (id === 'champions-vandal-mvp') return 'champions-vandal';
  if (id === 'gaia-vandal-blue') return 'gaia-vandal-white';
  if (id === 'kuronami-vandal-standard') return 'kuronami-vandal-white';
  return id;
}

module.exports = { validatePair, validateEquip, validatePack, readPackBlobs, validateSourcePair, sharedStem, isPlayerArms, validatePlayerArms, validateArmPoseMapping, isAbilityPack, validateAbilityPack, isKnownAuxiliary, validateKnownAuxiliary };
