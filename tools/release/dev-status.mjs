#!/usr/bin/env node
// Dev and Live channel status in one call: what each channel serves, what the last Dev sync published
// or why it stopped, what is waiting on dev and devtools, and whether dev merges cleanly into devtools.
//   node tools/release/dev-status.mjs [commit...]   commits: report whether the published Dev has them
import { execFileSync } from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..', '..');
const git = (...args) => {
  try {
    return execFileSync('git', args, { cwd: root, encoding: 'utf8', stdio: ['ignore', 'pipe', 'pipe'] }).trim();
  } catch (error) {
    return { failed: true, code: error.status, out: String(error.stdout || '').trim() };
  }
};
const ok = (r) => typeof r === 'string';
// The sync state lives in the main checkout's build folder, also when this runs in a worktree.
const common = git('rev-parse', '--path-format=absolute', '--git-common-dir');
const stateRoot = ok(common) ? path.dirname(common) : root;
const read = (rel) => {
  try { return fs.readFileSync(path.join(stateRoot, rel), 'utf8').replace(/^﻿/, '').trim(); } catch { return ''; }
};
const short = (sha) => (sha || '').slice(0, 8);

git('fetch', '-q', 'origin', 'dev', 'main');
const devtoolsFetch = git('fetch', '-q', 'devtools', 'devtools');

let channels = 'unreachable';
try {
  const res = await fetch('https://bambooz.dev/aimval/channels.json', { signal: AbortSignal.timeout(10000) });
  // The file starts with a signature line, then the JSON.
  const text = await res.text();
  const body = JSON.parse(text.slice(text.indexOf('{')));
  channels = `Dev ${body.dev}, Live ${body.live}`;
} catch (error) {
  channels = `unreachable (${error.message})`;
}
console.log(`channels: ${channels}`);

const [publishedDev, publishedDevtools] = read('build/github-dev/published-sources.txt').split(/\s+/);
const devHead = git('rev-parse', 'origin/dev');
const devtoolsHead = git('rev-parse', 'devtools/devtools');
const pending = (from, to) => {
  if (!from || !ok(to)) return 'unknown';
  const count = git('rev-list', '--count', `${from}..${to}`);
  if (!ok(count) || count === '0') return ok(count) ? 'none' : 'unknown';
  const files = git('diff', '--name-only', from, to);
  // Same rule as sync-dev.ps1 Test-DocsOnly: PATCH_NOTES.md ships in the build, other docs do not.
  const isDoc = (f) => f !== 'PATCH_NOTES.md' && (f.startsWith('docs/') || f.endsWith('.md'));
  const code = ok(files) ? files.split('\n').filter((f) => f && !isDoc(f)) : [];
  return `${count} commits${code.length ? `, ${code.length} non-doc files` : ', docs only (sync skips)'}`;
};
console.log(`published Dev source: dev ${short(publishedDev)}, devtools ${short(publishedDevtools)} (${read('build/github-dev/published.txt').slice(0, 12)})`);
console.log(`waiting on dev ${short(devHead)}: ${pending(publishedDev, devHead)}`);
console.log(`waiting on devtools ${ok(devtoolsHead) ? short(devtoolsHead) : '?'}: ${ok(devtoolsFetch) ? pending(publishedDevtools, devtoolsHead) : 'fetch failed'}`);

const logPath = path.join(stateRoot, 'build/github-dev/sync.log');
if (fs.existsSync(logPath)) {
  const age = Math.round((Date.now() - fs.statSync(logPath).mtimeMs) / 60000);
  const lines = read('build/github-dev/sync.log').split(/\r?\n/)
    .filter((l) => l.trim() && !/^\*+$|^(Windows PowerShell transcript|Start time|End time|Username|RunAs|Configuration|Machine|Host Application|Process ID|PS\w*Version|PSEdition|BuildVersion|CLRVersion|WSManStack|PSRemoting|Serialization)/.test(l.trim()));
  console.log(`last sync (${age} min ago):`);
  for (const line of lines.slice(-6)) console.log(`  ${line.trim().slice(0, 160)}`);
}

if (ok(devtoolsHead)) {
  const merge = git('merge-tree', '--write-tree', '--name-only', 'devtools/devtools', 'origin/dev');
  if (ok(merge)) {
    console.log('dev into devtools: merges cleanly');
  } else {
    const files = merge.out.split('\n').slice(1).filter((l) => l && !/^(Auto-merging|CONFLICT)/.test(l));
    console.log(`dev into devtools: CONFLICTS in ${files.join(', ') || 'unknown files'}; the Dev sync stops until the lead merges dev into devtools`);
  }
}

const liveVersion = read('build/github-live/published-version.txt');
const mainHead = git('rev-parse', 'origin/main');
console.log(`Live: published ${liveVersion || '?'} from ${short(read('build/github-live/published.txt'))}, origin/main ${ok(mainHead) ? short(mainHead) : '?'}`);

for (const commit of process.argv.slice(2)) {
  const inDev = publishedDev && ok(git('merge-base', '--is-ancestor', commit, publishedDev));
  const inTools = publishedDevtools && ok(git('merge-base', '--is-ancestor', commit, publishedDevtools));
  console.log(`${commit}: ${inDev || inTools ? 'in the published Dev' : 'NOT in the published Dev yet'}`);
}
