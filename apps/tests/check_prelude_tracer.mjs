// Read-only regression for the released standard chroma override. No asset edits.
// Usage: node apps/tests/check_prelude_tracer.mjs [installed game data root]
// The default checks the pinned source tree. Pass the actual installed game root
// to prove that the distribution contains the override, not merely source metadata.
import assert from 'node:assert/strict';
import { readFileSync, existsSync } from 'node:fs';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

const explicit = process.argv[2];
const root = explicit ? resolve(explicit) : resolve(dirname(fileURLToPath(import.meta.url)), '../..');
const id = 'prelude-chaos-vandal-standard';
const relative = 'data/overrides/tracers/' + id + '.json';
const file = explicit ? join(root, relative) : join(root, 'private', relative);
const read = path => JSON.parse(readFileSync(path, 'utf8'));
const doc = read(file);
assert.equal(doc.view, '1p');
assert.equal(doc.depth_test, false);
assert.ok(doc.lifetime > 0 && doc.particle_lifetime > 0 && doc.width_m > 0);
assert.ok(doc.strip, 'standard chroma must have its authored tracer strip, not the stock fallback');
const strip = doc.strip;
for (const [key, max] of [['frames', 64], ['along', 4096], ['across', 64]]) {
  assert.ok(Number.isInteger(strip[key]) && strip[key] >= 1 && strip[key] <= max, key);
}
assert.ok((strip.along - 1) * Math.max(1, strip.across - 1) * 6 <= 131072);
const count = strip.frames * strip.along * strip.across * 4;
assert.ok(Array.isArray(strip.rgba), 'the pinned authored strip uses numeric RGBA');
assert.equal(strip.rgba.length, count);
assert.ok(strip.rgba.every(Number.isFinite));
assert.ok(strip.rgba.some((v, i) => i % 4 === 3 && v > 0), 'strip has no visible alpha');
const catalog = read(join(root, 'data/tracers/tracers.json'));
assert.ok(Object.hasOwn(catalog.skins, id));
assert.ok(catalog.tracers[catalog.skins[id]], 'stock fallback must reference a real style');
const registry = explicit ? join(root, 'data/skins/registry.json') : join(root, 'private/data/skins/registry.json');
assert.ok(existsSync(registry), 'missing skin registry');
const variants = read(registry).skins.flatMap(s => s.variants ?? []);
assert.ok(variants.some(v => v.id === id), 'standard chroma missing from registry');
console.log('Prelude standard tracer override metadata and strip valid (' + (explicit ? 'installed root' : 'source only') + ').');
