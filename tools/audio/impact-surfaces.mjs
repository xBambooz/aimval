// Builds the bullet impact surface data from extractor output. Called by extract-impact-surfaces.ps1.
//
//   node tools/audio/impact-surfaces.mjs <treeDir> <vgmstream> <assets> <dataDir>
//
//   treeDir   extractor `wwisetree` output (wwisetree.txt and wem/<id>.wem) for the
//             Events_Bullet_Impacts events
//   assets    assets-local root (git-ignored); wavs go to media/impacts/<surface>/
//   dataDir   data/ folder; writes audio/impact-surfaces.json
//
// Play_Bullet_Impact_FirstImpact is a switch container on the shooter relation (Enemy, Ally, Self)
// and then on SurfaceType. A surface value holds one or two random sequences that Wwise plays
// together, so each sequence is a layer and a hit plays one wem of every layer. The three relations
// hold the same wems per surface (asserted below), so the manifest keeps one set.
import { execFileSync } from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';

const [treeDir, vgm, assets, dataDir] = process.argv.slice(2);
if (!dataDir) throw new Error('usage: impact-surfaces.mjs <treeDir> <vgmstream> <assets> <dataDir>');

const eventName = 'Play_Bullet_Impact_FirstImpact';
const relations = new Map(); // relation -> surface -> layer id -> wems
const unnamed = new Set();
let inEvent = false;
let eventPath = '';
let foundEvent = '';
const stack = [];
for (const line of fs.readFileSync(path.join(treeDir, 'wwisetree.txt'), 'utf8').split(/\r?\n/)) {
  if (line.startsWith('== ')) {
    eventPath = line.slice(3);
    inEvent = eventPath.endsWith(`/${eventName}.${eventName}`);
    if (inEvent) foundEvent = eventPath;
    stack.length = 0;
    continue;
  }
  if (!inEvent) continue;
  const indent = line.match(/^ */)[0].length;
  const text = line.trim();
  while (stack.length && stack[stack.length - 1].indent >= indent) stack.pop();
  const value = text.match(/^value (.*)$/);
  if (value) stack.push({ indent, kind: 'value', name: value[1] });
  const sequence = text.match(/^random-sequence (\d+)/);
  if (sequence) stack.push({ indent, kind: 'sequence', name: sequence[1] });
  const sound = text.match(/^sound \d+ wem=(\d+)/);
  if (!sound) continue;
  const values = stack.filter((s) => s.kind === 'value');
  const layer = stack.filter((s) => s.kind === 'sequence').pop();
  if (values.length !== 2 || !layer) continue;
  const relation = values[0].name.replace(/\(\d+\)$/, '');
  const surface = values[1].name.match(/^([A-Za-z]\w*)\((\d+)\)$/);
  if (!surface) {
    unnamed.add(values[1].name);
    continue;
  }
  const bySurface = relations.get(relation) ?? new Map();
  relations.set(relation, bySurface);
  const layers = bySurface.get(surface[1]) ?? new Map();
  bySurface.set(surface[1], layers);
  const wems = layers.get(layer.name) ?? [];
  layers.set(layer.name, wems);
  wems.push(sound[1]);
}
if (!relations.has('Enemy')) throw new Error(`${eventName} has no Enemy relation in ${treeDir}`);

const shape = (layers) => JSON.stringify([...layers.values()].map((w) => [...w].sort()).sort());
for (const [relation, bySurface] of relations) {
  for (const [surface, layers] of bySurface) {
    if (shape(layers) !== shape(relations.get('Enemy').get(surface) ?? new Map())) {
      throw new Error(`relation ${relation} differs from Enemy for ${surface}`);
    }
  }
}

const surfaces = {};
const names = [...relations.get('Enemy').keys()].sort();
const ordered = ['Concrete', ...names.filter((n) => n !== 'Concrete')];
if (!relations.get('Enemy').has('Concrete')) throw new Error('Concrete has no impact clips');
for (const surface of ordered) {
  const layers = [...relations.get('Enemy').get(surface).values()];
  surfaces[surface] = {
    layers: layers.map((wems) => [...wems].sort((a, b) => Number(a) - Number(b)).map((wem) => {
      const relative = `media/impacts/${surface.toLowerCase()}/${wem}.wav`;
      const target = path.join(assets, relative);
      fs.mkdirSync(path.dirname(target), { recursive: true });
      execFileSync(vgm, ['-o', target, path.join(treeDir, 'wem', `${wem}.wem`)], { stdio: 'ignore' });
      return { path: relative };
    })),
  };
}

fs.writeFileSync(path.join(dataDir, 'audio', 'impact-surfaces.json'), JSON.stringify({
  version: 1,
  event: foundEvent,
  defaultSurface: 'Concrete',
  gain: 0.8,
  provisional: 'gain and attenuation are not extracted: the Wwise volume and attenuation ShareSet are '
    + 'not readable with the current parser, see docs/PARITY_SPECS_2026-12-09.md, Surface audio',
  unnamedSurfaceValues: [...unnamed].sort(),
  surfaces,
}, null, 1) + '\n', 'utf8');
const count = Object.values(surfaces).reduce((n, s) => n + s.layers.flat().length, 0);
console.log(`${ordered.length} surfaces, ${count} clips, unnamed: ${[...unnamed].join(', ') || 'none'}`);
