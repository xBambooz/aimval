// Builds the footstep surface data from extractor output. Called by extract-footstep-surfaces.ps1.
//
//   node tools/audio/footstep-surfaces.mjs <treeDir> <miDir> <pmDir> <mapsDir> <vgmstream> <assets> <dataDir>
//   node tools/audio/footstep-surfaces.mjs --materials <mapsDir>   extractor regex for the map GLB materials
//   node tools/audio/footstep-surfaces.mjs --parents <miDir>       extractor regex for parents not exported yet
//
//   treeDir   extractor `wwisetree` output (wwisetree.txt and wem/<id>.wem) for the boot Run and Land events
//   miDir     extractor `json` output for the materials of every map GLB and their parents
//   pmDir     extractor `json` output for ShooterGame/Content/Environment/PhysicalMaterials
//   mapsDir   upstream aim-maps folder, read for the material names each map GLB uses
//   assets    assets-local root (git-ignored); wavs go to media/footsteps/<surface>/
//   dataDir   data/ folder; writes audio/footstep-surfaces.json and footstep-materials.json
import { execFileSync } from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';

const escapeRegex = (text) => text.replace(/[.*+?^${}()|[\]\\]/g, (c) => '\\' + c);
const readJson = (file) => JSON.parse(fs.readFileSync(file, 'utf8'));
const writeJson = (file, value) => fs.writeFileSync(file, JSON.stringify(value, null, 1) + '\n', 'utf8');

const walk = (dir, out = []) => {
  for (const entry of fs.readdirSync(dir, { withFileTypes: true })) {
    const full = path.join(dir, entry.name);
    if (entry.isDirectory()) walk(full, out);
    else out.push(full);
  }
  return out;
};

// Material and material instance JSON under dir, keyed by game path: { phys, parent }.
const loadMaterialDocs = (dir) => {
  const docs = new Map();
  for (const file of walk(dir)) {
    let doc;
    try { doc = readJson(file); } catch { continue; }
    const entry = doc.find((e) => /^Material(Instance.*)?$/.test(e.Type ?? ''));
    if (!entry) continue;
    const key = '/Game/' + path.relative(path.join(dir, 'ShooterGame/Content'), file)
      .replace(/\\/g, '/').replace(/\.json$/, '');
    const physical = entry.Properties?.PhysMaterial?.ObjectPath?.split('/').pop().replace(/\.\d+$/, '');
    const parent = entry.Properties?.Parent?.ObjectPath?.replace(/\.\d+$/, '');
    docs.set(key, { phys: physical, parent });
  }
  return docs;
};

const glbMaterialNames = (mapsDir) => {
  const names = new Set();
  for (const file of fs.readdirSync(mapsDir).filter((f) => f.endsWith('.glb'))) {
    const fd = fs.openSync(path.join(mapsDir, file), 'r');
    const head = Buffer.alloc(20);
    fs.readSync(fd, head, 0, 20, 0);
    const json = Buffer.alloc(head.readUInt32LE(12));
    fs.readSync(fd, json, 0, json.length, 20);
    fs.closeSync(fd);
    for (const material of JSON.parse(json.toString('utf8')).materials ?? []) names.add(material.name);
  }
  return names;
};

if (process.argv[2] === '--materials') {
  const names = [...glbMaterialNames(process.argv[3])].filter(Boolean).map(escapeRegex);
  console.log('Content/.*/(' + names.join('|') + ')\\.uasset$');
  process.exit(0);
}
if (process.argv[2] === '--parents') {
  const docs = loadMaterialDocs(process.argv[3]);
  const missing = new Set();
  for (const doc of docs.values()) {
    if (doc.phys || !doc.parent?.startsWith('/Game/') || docs.has(doc.parent)) continue;
    missing.add(doc.parent.slice('/Game/'.length));
  }
  console.log(missing.size ? 'Content/(' + [...missing].map(escapeRegex).join('|') + ')\\.uasset$' : '');
  process.exit(0);
}

const [treeDir, miDir, pmDir, mapsDir, vgm, assets, dataDir] = process.argv.slice(2);
if (!dataDir) throw new Error('usage: footstep-surfaces.mjs <treeDir> <miDir> <pmDir> <mapsDir> <vgmstream> <assets> <dataDir>');

// 1. Wwise: wem ids per surface for each event. The dump lists switch values as nested `value` lines.
const events = {};
let event = null;
const stack = [];
for (const line of fs.readFileSync(path.join(treeDir, 'wwisetree.txt'), 'utf8').split(/\r?\n/)) {
  if (line.startsWith('== ')) {
    event = line.slice(3);
    events[event] = {};
    stack.length = 0;
    continue;
  }
  const indent = line.match(/^ */)[0].length;
  const text = line.trim();
  while (stack.length && stack[stack.length - 1].indent >= indent) stack.pop();
  const value = text.match(/^value (.*)$/);
  if (value) stack.push({ indent, kind: 'value', name: value[1] });
  const group = text.match(/^switch-container \d+ group=(\w+)/);
  if (group) stack.push({ indent, kind: 'group', name: group[1] });
  const sound = text.match(/^sound \d+ wem=(\d+)/);
  if (sound) {
    // The innermost value is the SurfaceType value. Outer values are state and perspective.
    const surface = stack.filter((s) => s.kind === 'value').pop()?.name ?? '';
    (events[event][surface] ??= new Set()).add(sound[1]);
  }
}
const eventByKind = (kind) => Object.keys(events).find((name) => name.includes(`_${kind}.`));
const kinds = { run: eventByKind('Run'), land: eventByKind('Land') };
if (!kinds.run || !kinds.land) throw new Error('Run and Land events are both required');

// Surface values that carry a name (name(hash)). Unnamed hashes stay out: no invented mapping.
// The perspective and state branches of one boot hold the same wems per surface, so merging them
// into one pool loses nothing. Surfaces without both a run and a land set are dropped.
const surfaces = {};
for (const [kind, name] of Object.entries(kinds)) {
  for (const [key, wems] of Object.entries(events[name])) {
    const parsed = key.match(/^([A-Za-z]\w*)\((\d+)\)$/);
    if (!parsed) continue;
    (surfaces[parsed[1]] ??= {})[kind] = [...wems].sort((a, b) => Number(a) - Number(b));
  }
}
const names = Object.keys(surfaces).filter((n) => surfaces[n].run && surfaces[n].land).sort();
// Surfaces with bullet impact clips but no footstep set. They still need a map material binding so a hit
// on a glass pane or a pipe resolves them (see tools/audio/impact-surfaces.mjs). Footsteps on them
// play the default surface.
const impactOnly = ['Glass', 'Tree', 'Impenetrable', 'CFabric', 'MetalPipe', 'Cloth'];
const ordered = ['Concrete', ...names.filter((n) => n !== 'Concrete')];

// 2. Physical materials: effective audio surface id, then the Wwise value of the same name.
const pm = {};
for (const file of walk(pmDir)) {
  const props = readJson(file).find((e) => e.Properties)?.Properties ?? {};
  const id = (v) => (v ? Number(String(v).match(/SurfaceType(\d+)/)?.[1]) : undefined);
  pm[path.basename(file, '.json')] = { surface: id(props.SurfaceType), audio: id(props.AudioSurfaceType) };
}
const audioToSurface = {};
for (const [name, value] of Object.entries(pm)) {
  const own = value.audio ?? value.surface;
  const surface = name.replace(/^M_/, '').replace(/_/g, '');
  // A physical material names its own surface only when its audio id is its own surface id.
  if (own !== undefined && own === (value.surface ?? own) && (ordered.includes(surface) || impactOnly.includes(surface))) {
    audioToSurface[own] = surface;
  }
}

// 3. Materials used by the map GLBs, with the physical material each one names. An instance
// without its own PhysMaterial takes the one of its parent chain (BaseEnv_MAT_V4 is Concrete).
const docs = loadMaterialDocs(miDir);
const physicalOf = (key, depth = 0) => {
  const doc = key && docs.get(key);
  if (!doc || depth > 6) return undefined;
  return doc.phys ?? physicalOf(doc.parent, depth + 1);
};
const byName = {};
for (const key of docs.keys()) {
  const physical = physicalOf(key);
  if (physical) (byName[path.posix.basename(key)] ??= new Set()).add(physical);
}
const materials = {};
const conflicts = [];
let unmapped = 0;
for (const material of [...glbMaterialNames(mapsDir)].sort()) {
  const surfaceSet = new Set([...(byName[material] ?? [])].map((p) => {
    const value = pm[p];
    return value ? audioToSurface[value.audio ?? value.surface] : undefined;
  }));
  if (surfaceSet.size > 1) { conflicts.push(material); continue; }
  const surface = [...surfaceSet][0];
  if (surface) materials[material] = surface; else unmapped++;
}

// 4. WEM to WAV, named by surface and wem id so reruns are stable.
const manifestSurfaces = {};
for (const surface of ordered) {
  manifestSurfaces[surface] = { run: [], land: [] };
  for (const kind of ['run', 'land']) {
    for (const wem of surfaces[surface][kind]) {
      const relative = `media/footsteps/${surface.toLowerCase()}/${kind}_${wem}.wav`;
      const target = path.join(assets, relative);
      fs.mkdirSync(path.dirname(target), { recursive: true });
      execFileSync(vgm, ['-o', target, path.join(treeDir, 'wem', `${wem}.wem`)], { stdio: 'ignore' });
      manifestSurfaces[surface][kind].push({ path: relative });
    }
  }
}

writeJson(path.join(dataDir, 'audio', 'footstep-surfaces.json'), {
  version: 1,
  boot: 'QuietSneaker',
  events: { run: kinds.run, land: kinds.land },
  defaultSurface: 'Concrete',
  surfaces: manifestSurfaces,
});
// One line: CMake embeds this file in the sim library, see step_material_data.hpp.in.
fs.writeFileSync(path.join(dataDir, 'footstep-materials.json'), JSON.stringify({ version: 1, materials }) + '\n', 'utf8');
console.log(`${ordered.length} surfaces, ${Object.keys(materials).length} mapped materials, `
  + `${unmapped} without a footstep surface, ${conflicts.length} conflicting: ${conflicts.join(', ')}`);
