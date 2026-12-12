import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { test } from 'node:test';
import { fileURLToPath } from 'node:url';

const relay = fileURLToPath(new URL('../official-results.mjs', import.meta.url));
const result = 'AimVal result ' + JSON.stringify({ sceneId: 'scene', completed: true,
    practice: false, players: [{}, {}] }) + '\n';

test('relay selects the configured destination and rejects invalid origins', t => {
    const dir = mkdtempSync(join(tmpdir(), 'aimval-relay-'));
    t.after(() => rmSync(dir, { recursive: true, force: true }));
    const mock = join(dir, 'fetch.cjs');
    const capture = join(dir, 'request.json');
    writeFileSync(mock, `global.fetch = async (url, options) => {
        require('node:fs').writeFileSync(process.env.CAPTURE, JSON.stringify({
            url, redirect: options.redirect, method: options.method,
            authorized: options.headers.Authorization === 'Bearer test-secret',
            body: JSON.parse(options.body)
        }));
        return { ok: true, arrayBuffer: async () => new ArrayBuffer(0) };
    };`);
    function run(origin) {
        const env = { ...process.env, AIMVAL_LOBBY_SECRET: 'test-secret', PORT: '7410',
            STATE_DIRECTORY: dir, CAPTURE: capture };
        delete env.AIMVAL_PUBLIC_ORIGIN;
        if (origin !== undefined) env.AIMVAL_PUBLIC_ORIGIN = origin;
        return spawnSync(process.execPath, ['--require', mock, relay], { env, input: result, encoding: 'utf8' });
    }
    for (const [origin, expected] of [[undefined, 'http://127.0.0.1:7410'],
        ['https://bambooz.dev', 'https://bambooz.dev']]) {
        const child = run(origin);
        assert.equal(child.status, 0, child.stderr);
        const request = JSON.parse(readFileSync(capture, 'utf8'));
        assert.equal(request.url, expected + '/aimval/lobby/community');
        assert.equal(request.redirect, 'error');
        assert.equal(request.method, 'POST');
        assert.equal(request.authorized, true);
        assert.equal(request.body.op, 'results');
        assert.equal(request.body.sceneId, 'scene');
    }
    for (const origin of ['', 'http://example.com', 'https://user@example.com',
        'https://example.com/path', 'https://example.com?', 'https://example.com#',
        'https://example.com\\evil']) {
        const child = run(origin);
        assert.notEqual(child.status, 0, origin);
        assert.match(child.stderr, /Invalid relay configuration/);
        assert(!child.stderr.includes('test-secret'));
    }
});
