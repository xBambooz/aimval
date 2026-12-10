'use strict';
// Offscreen 3P hold captures: one PNG per weapon and motion with `aimval.exe --agent-shot`.
// Usage: node tools/agents/capture-3p-holds.cjs <aimval.exe> <outdir> [weapons...]
// The agent stands on the Ascent attacker spawn and is shot from the side. No window, no input.
const { spawnSync } = require('node:child_process');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const [exe, outdir, ...rest] = process.argv.slice(2);
if (!exe || !outdir) throw new Error('usage: capture-3p-holds.cjs <aimval.exe> <outdir> [weapons...]');
const weapons = rest.length ? rest : ['classic', 'sheriff', 'vandal', 'melee'];
const motions = [['stand', 0], ['run', 0.15], ['crouch', 0]];
fs.mkdirSync(outdir, { recursive: true });
const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'holds-'));
for (const weapon of weapons) {
  for (const [motion, seconds] of motions) {
    const json = path.join(tmp, `${weapon}-${motion}.json`);
    fs.writeFileSync(json, JSON.stringify({ position: [-31, 4.0, -44.7], yaw: 0, look: 'default', motion, weapon, seconds, outline: false }));
    const out = path.resolve(outdir, `${weapon}-${motion}.png`);
    if (fs.existsSync(out)) fs.unlinkSync(out);
    const r = spawnSync(exe, ['--shot', 'ascent', '0', '--agent-shot', json, '--eye', '-28', '5.4', '-44.7', '--yaw', '90', '--pitch', '0',
      '--shot-size', '960x720', '--out', out], { encoding: 'utf8', cwd: path.dirname(exe), timeout: 180000 });
    console.log(weapon, motion, 'exit', r.status, fs.existsSync(out) ? 'ok' : 'MISSING', (r.stderr || '').trim().split('\n').slice(-1)[0]);
  }
}
