'use strict';
// Rebuilds the Tung Tung Tung Sahur third-person agent pack from the downloaded zip.
//
//   node tools/agents/build-tung-sahur.cjs [--zip path] [--importer path] [--blender path]
//
// 1. extracts the zip into its own folder under assets-local/custom/tung-sahur (never committed),
// 2. dumps the runtime agent rig in its bind pose (rig-skeleton.cjs),
// 3. skins the model to that rig headless in Blender (tung-sahur-skin.py),
// 4. writes the mesh blobs and a 1024 px albedo, then runs aimval_import --agent-rig <dir> tung,
//    which produces assets-local/content/agents/tung.pack.
// Needs content/agents/rig.pack (aimval_import --agents) and Blender. Treat the zip as untrusted:
// it is only read as data (a tar extract and Blender's FBX importer), never run.
const fs = require('node:fs');
const path = require('node:path');
const { spawnSync } = require('node:child_process');
const assert = require('node:assert/strict');
const { readPng, encodePng } = require('../skins/lib/png.cjs');

const repo = path.resolve(__dirname, '../..');
const option = (name, fallback) => {
  const at = process.argv.indexOf('--' + name);
  return at >= 0 ? process.argv[at + 1] : fallback;
};
const home = process.env.USERPROFILE || process.env.HOME || '';
const zip = option('zip', path.join(home, 'Downloads', 'tung-tung-tung-sahur.zip'));
const customDir = path.join(repo, 'assets-local/custom/tung-sahur');
const workDir = path.join(repo, 'build/tmp/tung-sahur');
const stageDir = path.join(repo, 'assets-local/agents-extracted/tung');
const importer = option('importer', path.join(repo, 'build/dev/apps/import/aimval_import.exe'));
const blender = option('blender',
  'C:/Program Files (x86)/Steam/steamapps/common/Blender/blender.exe');

function run(command, args, options = {}) {
  const result = spawnSync(command, args, { stdio: 'inherit', cwd: repo, ...options });
  assert.equal(result.status, 0, `${path.basename(command)} failed (${result.status})`);
}

const model = path.join(customDir, 'source', 'tung tung tung sahur.fbx');
const texture = path.join(customDir, 'textures', 'shaded.png');
if (!fs.existsSync(model)) {
  assert(fs.existsSync(zip), 'Missing model zip ' + zip + ' (pass --zip)');
  fs.mkdirSync(customDir, { recursive: true });
  run('tar', ['-xf', zip, '-C', customDir]);
}
assert(fs.existsSync(model) && fs.existsSync(texture), 'The zip must hold source/*.fbx and textures/shaded.png');

fs.mkdirSync(workDir, { recursive: true });
const rigJson = path.join(workDir, 'rig-bind.json');
const skinJson = path.join(workDir, 'skin.json');
run(process.execPath, [path.join(__dirname, 'rig-skeleton.cjs'), rigJson,
  path.join(repo, 'content/agents/rig.pack'), 'bind']);
run(blender, ['-b', '--factory-startup', '--python', path.join(__dirname, 'tung-sahur-skin.py'),
  '--', model, rigJson, skinJson]);

const rig = JSON.parse(fs.readFileSync(rigJson, 'utf8'));
const skin = JSON.parse(fs.readFileSync(skinJson, 'utf8'));
const count = skin.positions.length;
assert(count > 0 && count <= 65536, 'Invalid vertex count ' + count);

const inverseRigid = m => {
  const r = [m[0], m[4], m[8], 0, m[1], m[5], m[9], 0, m[2], m[6], m[10], 0, 0, 0, 0, 1];
  r[12] = -(r[0] * m[12] + r[4] * m[13] + r[8] * m[14]);
  r[13] = -(r[1] * m[12] + r[5] * m[13] + r[9] * m[14]);
  r[14] = -(r[2] * m[12] + r[6] * m[13] + r[10] * m[14]);
  return r;
};
const inverseBind = Buffer.alloc(rig.names.length * 64);
rig.world.forEach((matrix, i) => inverseRigid(matrix).forEach((v, k) => inverseBind.writeFloatLE(v, i * 64 + k * 4)));

const clamp16 = v => Math.max(-32767, Math.min(32767, Math.round(v)));
const position = Buffer.alloc(count * 6), normal = Buffer.alloc(count * 3), uv = Buffer.alloc(count * 4);
const joints = Buffer.alloc(count * 4), weights = Buffer.alloc(count * 4);
for (let i = 0; i < count; i++) {
  for (let k = 0; k < 3; k++) {
    position.writeInt16LE(clamp16(skin.positions[i][k] * 10), i * 6 + k * 2);
    normal.writeInt8(Math.max(-127, Math.min(127, Math.round(skin.normals[i][k] * 127))), i * 3 + k);
  }
  for (let k = 0; k < 2; k++) {
    uv.writeUInt16LE(Math.max(0, Math.min(65535, Math.round(skin.uvs[i][k] * 65535))), i * 4 + k * 2);
  }
  const quant = skin.weights[i].map(w => Math.round(w * 255));
  const biggest = quant.indexOf(Math.max(...quant));
  quant[biggest] += 255 - quant.reduce((a, b) => a + b, 0);
  for (let k = 0; k < 4; k++) {
    joints[i * 4 + k] = quant[k] > 0 ? skin.joints[i][k] : 0;
    weights[i * 4 + k] = quant[k];
  }
}
// The agent pack decoder reverses the winding for the mirrored actor transform.
const indices = Buffer.alloc(skin.triangles.length * 6);
skin.triangles.forEach(([a, b, c], t) => {
  indices.writeUInt16LE(a, t * 6);
  indices.writeUInt16LE(c, t * 6 + 2);
  indices.writeUInt16LE(b, t * 6 + 4);
});

const chunks = [position, normal, uv, joints, weights, indices];
const layout = [];
let at = 0;
for (const chunk of chunks) { layout.push(at); at += chunk.length; }
layout.push(at);

// 1024 px albedo from the 2048 px source (2x2 average); opaque.
const source = readPng(texture);
const size = source.width >> 1;
assert(source.width === source.height && size >= 256, 'Unexpected albedo size');
const half = Buffer.alloc(size * size * 4);
const sum = [0, 0, 0];
for (let y = 0; y < size; y++) {
  for (let x = 0; x < size; x++) {
    for (let c = 0; c < 3; c++) {
      let total = 0;
      for (const [dx, dy] of [[0, 0], [1, 0], [0, 1], [1, 1]]) {
        total += source.rgba[((y * 2 + dy) * source.width + x * 2 + dx) * 4 + c];
      }
      half[(y * size + x) * 4 + c] = Math.round(total / 4);
      sum[c] += half[(y * size + x) * 4 + c];
    }
    half[(y * size + x) * 4 + 3] = 255;
  }
}
const mean = sum.map(v => Math.round(v / (size * size)));

fs.mkdirSync(stageDir, { recursive: true });
fs.writeFileSync(path.join(stageDir, 'mesh.json'), JSON.stringify({
  albedo: 'tung-albedo.png', layout, verts: count, tris: skin.triangles.length, mean
}));
fs.writeFileSync(path.join(stageDir, 'mesh.bin'), Buffer.concat([...chunks, inverseBind]));
fs.writeFileSync(path.join(stageDir, 'tung-albedo.png'), encodePng({ width: size, height: size, rgba: half }));
console.log(`Staged ${count} vertices, ${skin.triangles.length} triangles in ${stageDir}`);

assert(fs.existsSync(importer), 'Build aimval_import first: ' + importer);
run(importer, ['--agent-rig', stageDir, 'tung']);
