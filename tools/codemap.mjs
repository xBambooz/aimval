#!/usr/bin/env node
// Code map for agents: find where things are defined without reading whole files.
//   node tools/codemap.mjs                     subsystem table (dirs, files, lines, largest files)
//   node tools/codemap.mjs <word> [word...]    files and definitions matching the words, as path:line
//   node tools/codemap.mjs --outline <file>    every definition in one file, with line numbers
//   node tools/codemap.mjs --scripts [word...] helper scripts under tools/ with their purpose line;
//                                              check it before doing a multi-step procedure by hand
//   --limit N                                  max definition lines (default 60)
import { execFileSync } from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const codeExt = new Set(['.cpp', '.hpp', '.h', '.inc', '.mjs', '.cjs', '.js', '.ps1', '.py', '.rs', '.sh', '.rml', '.rcss']);

const args = process.argv.slice(2);
let limit = 60;
let outline = null;
let scripts = false;
const words = [];
for (let i = 0; i < args.length; i++) {
  if (args[i] === '--limit') limit = Number(args[++i]) || limit;
  else if (args[i] === '--outline') outline = args[++i];
  else if (args[i] === '--scripts') scripts = true;
  else words.push(args[i].toLowerCase());
}

const tracked = execFileSync('git', ['ls-files', '-z'], { cwd: root, encoding: 'utf8', maxBuffer: 64 << 20 })
  .split('\0')
  .filter((f) => f && codeExt.has(path.extname(f).toLowerCase()));

const keywords = /^(if|for|while|switch|return|else|do|case|using|typedef|namespace|template|static_assert|catch|delete|new|throw|co_return)\b/;
const cppType = /^\s*(?:template\s*<.*>\s*)?(class|struct|enum\s+class|enum|union)\s+(?:\[\[[^\]]*\]\]\s*)?([A-Za-z_]\w*)/;
const cppFunc = /^([A-Za-z_~][\w:<>,*&\s~\[\]]*?)\b((?:[A-Za-z_]\w*::)*(?:~?[A-Za-z_]\w*|operator\S+))\s*\(/;
const cppLambda = /^\s*(?:static\s+)?(?:const\s+)?auto\s+([A-Za-z_]\w*)\s*=\s*\[/;
const testCase = /^\s*(TEST_CASE|SUBCASE|TEST_SUITE)\s*\(\s*"([^"]+)"/;
const jsFunc = /^(?:export\s+)?(?:default\s+)?(?:async\s+)?function\s*\*?\s*([A-Za-z_$][\w$]*)/;
const jsArrow = /^(?:export\s+)?(?:const|let)\s+([A-Za-z_$][\w$]*)\s*=\s*(?:async\s*)?(?:\([^)]*\)|[A-Za-z_$][\w$]*)\s*=>/;
const jsClass = /^(?:export\s+)?(?:default\s+)?class\s+([A-Za-z_$][\w$]*)/;
const psFunc = /^\s*function\s+([\w-]+)/i;
const pyDef = /^(?: {4})?(def|class)\s+(\w+)/;
const rsDef = /^\s*(?:pub(?:\([^)]*\))?\s+)?(?:async\s+)?(fn|struct|enum|trait|mod)\s+(\w+)/;

function definitions(file, lines) {
  const ext = path.extname(file).toLowerCase();
  const defs = [];
  const add = (i, kind, name) => defs.push({ file, line: i + 1, kind, name });
  lines.forEach((text, i) => {
    let m;
    if (ext === '.cpp' || ext === '.hpp' || ext === '.h' || ext === '.inc') {
      const trimmed = text.trim();
      if ((m = testCase.exec(text))) return add(i, 'test', m[2]);
      if ((m = cppLambda.exec(text))) return add(i, 'lambda', m[1]);
      if ((m = cppType.exec(text))) {
        if (!(trimmed.endsWith(';') && !trimmed.includes('{'))) add(i, m[1].replace(/\s+/g, ' '), m[2]);
        return;
      }
      if (/^\s/.test(text) || trimmed.startsWith('#') || trimmed.startsWith('//') || keywords.test(trimmed)) return;
      if ((m = cppFunc.exec(text)) && !trimmed.endsWith(';') && !m[1].includes('=') && !/^[A-Z0-9_]+$/.test(m[2])) {
        add(i, 'fn', m[2]);
      }
    } else if (ext === '.mjs' || ext === '.cjs' || ext === '.js') {
      if ((m = jsFunc.exec(text)) || (m = jsArrow.exec(text))) add(i, 'fn', m[1]);
      else if ((m = jsClass.exec(text))) add(i, 'class', m[1]);
    } else if (ext === '.ps1') {
      if ((m = psFunc.exec(text))) add(i, 'fn', m[1]);
    } else if (ext === '.py') {
      if ((m = pyDef.exec(text))) add(i, m[1] === 'def' ? 'fn' : 'class', m[2]);
    } else if (ext === '.rs') {
      if ((m = rsDef.exec(text))) add(i, m[1], m[2]);
    }
  });
  return defs;
}

function purpose(lines) {
  for (const raw of lines.slice(0, 15)) {
    const text = raw.trim();
    if (!text || /^(#!|#pragma|#include|@echo off|setlocal|'use strict')/i.test(text)) continue;
    const m = /^(?:\/\/+|#|\/\*+|\*|<!--|--|::|rem\b|"""|''')\s*(.*?)\s*(?:\*\/|-->|"""|''')?$/i.exec(text);
    if (m && m[1] && !/^(SPDX|Copyright|eslint|@ts-|requires)/i.test(m[1])) return m[1].slice(0, 90);
    if (!m) return '';
  }
  return '';
}

function load(file) {
  const text = fs.readFileSync(path.join(root, file), 'utf8');
  return text.split(/\r?\n/);
}

function group(file) {
  const parts = file.split('/');
  return parts.length > 2 ? parts.slice(0, 2).join('/') : parts[0];
}

if (scripts) {
  const scriptExt = new Set(['.ps1', '.mjs', '.cjs', '.js', '.py', '.sh', '.bat', '.cmd', '']);
  const files = execFileSync('git', ['ls-files', '-z', 'tools', '*.bat'], { cwd: root, encoding: 'utf8' })
    .split('\0')
    .filter((f) => f && scriptExt.has(path.extname(f).toLowerCase()) && !f.includes('/tests/'));
  for (const file of files) {
    const line = `${file}  ${purpose(load(file))}`;
    if (words.every((w) => line.toLowerCase().includes(w))) console.log(line);
  }
  process.exit(0);
}

if (outline) {
  const file = path.relative(root, path.resolve(outline)).split(path.sep).join('/');
  const lines = load(file);
  console.log(`${file}  ${lines.length} lines  ${purpose(lines)}`);
  for (const d of definitions(file, lines)) console.log(`  ${d.line}  ${d.kind}  ${d.name}`);
  process.exit(0);
}

if (words.length === 0) {
  const groups = new Map();
  for (const file of tracked) {
    const lines = load(file).length;
    const g = groups.get(group(file)) ?? { files: 0, lines: 0, top: [] };
    g.files++;
    g.lines += lines;
    g.top.push({ file, lines });
    groups.set(group(file), g);
  }
  console.log('usage: node tools/codemap.mjs <words...> | --outline <file> | --scripts [words...]');
  console.log('dir  files  lines  largest');
  for (const [name, g] of [...groups].sort((a, b) => b[1].lines - a[1].lines)) {
    const top = g.top.sort((a, b) => b.lines - a.lines).slice(0, 3)
      .map((t) => `${path.basename(t.file)} ${t.lines}`).join(', ');
    console.log(`${name}  ${g.files}  ${g.lines}  ${top}`);
  }
  process.exit(0);
}

const files = [];
const defs = [];
for (const file of tracked) {
  const lower = file.toLowerCase();
  const lines = load(file);
  if (words.every((w) => lower.includes(w))) files.push({ file, lines: lines.length, purpose: purpose(lines) });
  for (const d of definitions(file, lines)) {
    const name = d.name.toLowerCase();
    const inName = words.filter((w) => name.includes(w)).length;
    if (!inName) continue;
    d.score = inName + 0.5 * words.filter((w) => lower.includes(w)).length;
    defs.push(d);
  }
}
defs.sort((a, b) => b.score - a.score || a.file.localeCompare(b.file) || a.line - b.line);
const code = defs.filter((d) => d.kind !== 'test');
const tests = defs.filter((d) => d.kind === 'test');
if (files.length) {
  console.log('files');
  for (const f of files.slice(0, 15)) console.log(`  ${f.file}  ${f.lines} lines  ${f.purpose}`);
  if (files.length > 15) console.log(`  ${files.length - 15} more files`);
}
console.log('definitions');
for (const d of code.slice(0, limit)) console.log(`  ${d.file}:${d.line}  ${d.kind}  ${d.name}`);
if (code.length > limit) console.log(`  ${code.length - limit} more, add a word or raise --limit`);
if (!code.length) console.log('  none; try a shorter word, then grep');
if (tests.length) console.log('tests');
for (const d of tests.slice(0, 15)) console.log(`  ${d.file}:${d.line}  ${d.name}`);
if (tests.length > 15) console.log(`  ${tests.length - 15} more tests`);
