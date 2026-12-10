import { execFileSync } from 'node:child_process';
import { readFileSync, writeFileSync } from 'node:fs';
import { fileURLToPath } from 'node:url';

// Patch notes built from commit subjects. The Dev channel publishes the list since the previous
// Dev version, and tools/release/release-live.ps1 turns the list since the previous Live tag into
// a PATCH_NOTES.md section. Merge, handoff, docs, test and tooling commits are not user facing.

const hidden = [
    /^merge\b/i, /^revert\b/i, /^wip\b/i, /^handoff\b/i, /^update handoff\b/i, /^resolve handoff\b/i,
    /^(document|record|research|spec)\b/i, /^release:/i, /^tests?:/i,
    /^(add|fix|test|port)\b.*\btests?\b/i, /^test\b/i, /^(add|start) .*\b(spec|research)\b/i,
    /^trigger test\b/i, /^allow isolated\b/i, /^build updater\b/i,
    /\b(capture (aid|hook|script)|test hook|doctests?|handoff|worker stopped|usage limit)\b/i,
    /^dev (and live branches|channel builds|publish)\b/i, /^dev tools\b/i, /^extract\b/i, /\bAIMVAL_TEST_/, /\bspec\b/i,
];

const longDashes = new RegExp(`[${String.fromCharCode(0x2013)}${String.fromCharCode(0x2014)}]`, 'g');

export function userFacing(subject) {
    const text = subject.trim().replace(/\s*\((unbuilt|not yet captured|WIP)[^)]*\)\s*$/i, '');
    if (!text || hidden.some(pattern => pattern.test(text))) return undefined;
    // Notes follow the dash free house style, so long dashes become hyphens.
    return text.replace(longDashes, '-');
}

function git(repo, args) {
    return execFileSync('git', ['-C', repo, ...args], {
        encoding: 'utf8', maxBuffer: 16 * 1024 * 1024,
    }).trimEnd();
}

// The Dev channel builds devtools with dev merged in, so notes come from the dev branch only and
// never list dev tools commits.
export function devHead(repo) {
    for (const ref of ['refs/remotes/published/dev', 'refs/heads/dev', 'refs/remotes/origin/dev']) {
        try { git(repo, ['rev-parse', '--verify', '--quiet', ref]); return ref; } catch { }
    }
    return 'HEAD';
}

// Newest first, duplicates dropped, at most `cap` lines. `since` is a commit id, tag or empty.
export function generateNotes(repo, since, head = 'HEAD', cap = 25) {
    const range = since ? `${since}..${head}` : head;
    const out = git(repo, ['log', '--no-merges', '--format=%s', range]);
    const seen = new Set();
    const lines = [];
    for (const subject of out.split(/\r?\n/)) {
        const line = userFacing(subject);
        if (!line || seen.has(line.toLowerCase())) continue;
        seen.add(line.toLowerCase());
        lines.push(`- ${line.endsWith('.') ? line : `${line}.`}`);
        if (lines.length === cap) break;
    }
    return lines.join('\n');
}

// Writes `## <version>` into PATCH_NOTES.md and resets `## Next release`. Hand written notes in
// Next release win; when it is empty the generated list is used.
export function writeLiveSection(file, version, generated) {
    const text = readFileSync(file, 'utf8').replace(/\r\n/g, '\n');
    const match = /^## Next release\n([\s\S]*?)(?=^## |$(?![\s\S]))/m.exec(text);
    if (!match) throw new Error('PATCH_NOTES.md is missing the Next release section');
    const written = match[1].trim();
    const body = written || generated;
    const next = text.slice(0, match.index) + '## Next release\n\n' +
        `## ${version}\n\n${body}\n\n` + text.slice(match.index + match[0].length);
    writeFileSync(file, next.replace(/\n{3,}/g, '\n\n'), 'utf8');
}

if (process.argv[1] === fileURLToPath(import.meta.url)) {
    const [command, repo, a, b] = process.argv.slice(2);
    if (command === 'list') console.log(generateNotes(repo, a || undefined, b || 'HEAD'));
    else if (command === 'live') {
        // node patch-notes.mjs live <repo> <version> <since>
        writeLiveSection(`${repo}/PATCH_NOTES.md`, a, generateNotes(repo, b || undefined));
    } else throw new Error('Usage: patch-notes.mjs list|live <repo> ...');
}
