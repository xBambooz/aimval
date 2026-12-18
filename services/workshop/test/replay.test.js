const { test } = require('node:test');
const assert = require('node:assert/strict');
const { gzipSync } = require('node:zlib');

test('encoded replay respects both output limits', async () => {
    const { encodeReplay } = await import('../replay.mjs');
    const recording = { text: 'hello' };
    const json = JSON.stringify(recording);
    const compressed = gzipSync(json);
    assert.equal(encodeReplay(recording, Buffer.byteLength(json), compressed.length), compressed.toString('base64'));
    assert.throws(() => encodeReplay(recording, Buffer.byteLength(json) - 1, compressed.length), { statusCode: 413 });
    assert.throws(() => encodeReplay(recording, Buffer.byteLength(json), compressed.length - 1), { statusCode: 413 });
});

test('bounded replay decoder validates recordings', async () => {
    const { decodeReplay, MAX_COMPRESSED_BYTES, MAX_EXPANDED_BYTES, MAX_TICKS } = await import('../replay.mjs');
    const row = Object.fromEntries(['movement.jump', 'movement.crouch', 'movement.walk', 'movement.use', 'fire', 'reload', 'alternate', 'inspect', 'inspectHeld', 'naruKami', 'kuronamiMelee', 'ability1', 'ability1Held', 'ability2', 'ability3', 'ultimate', 'glide', 'weaponSelect'].map(k => [k, false]));
    Object.assign(row, { meleeSwingCount: 3, 'movement.forward': 0, 'movement.strafe': 0, 'movement.view.yaw': 0, 'movement.view.pitch': 0, shotView: null, zoom: null });
    const recording = { version: 1, seed: 123, inputs: [row] };
    const pack = value => ({ run: gzipSync(JSON.stringify(value)).toString('base64') });
    assert.deepEqual(decodeReplay(pack(recording)), recording);
    const v2 = { ...recording, version: 2, agent: 'jett', movementRuleset: 'valorant' };
    for (const agent of ['none', 'jett', 'neon', 'chamber', 'reyna', 'iso', 'raze']) {
        for (const movementRuleset of ['valorant', 'upstream']) {
            const value = { ...v2, agent, movementRuleset };
            assert.deepEqual(decodeReplay(pack(value)), value);
        }
    }
    for (const value of [
        { ...v2, agent: 'Jett' }, { ...v2, agent: '../jett' }, { ...v2, agent: 'unknown' },
        { ...v2, movementRuleset: 'unknown' }, { ...v2, movementRuleset: '../valorant' },
        { ...v2, agent: undefined }, { ...v2, movementRuleset: undefined }, { ...v2, path: 'private' },
        { ...v2, inputs: [{ ...row, fire: 1 }] }, { ...recording, agent: 'jett' },
        { ...v2, version: 3 },
    ]) assert.throws(() => decodeReplay(pack(value)));
    assert.throws(() => decodeReplay({ run: 'not base64!' }));
    assert.throws(() => decodeReplay(pack({ ...recording, inputs: [] })));
    assert.throws(() => decodeReplay(pack({ ...recording, path: 'private' })));
    assert.throws(() => decodeReplay(pack({ ...recording, inputs: [{ ...row, fire: 1 }] })));
    assert.throws(() => decodeReplay(pack({ ...recording, inputs: [{ ...row, identity: 'x' }] })));
    assert.throws(() => decodeReplay({ ...pack(recording), identity: 'x' }));
    assert.throws(() => decodeReplay({ run: Buffer.alloc(MAX_COMPRESSED_BYTES + 1).toString('base64') }));
    assert.throws(() => decodeReplay({ run: gzipSync(Buffer.alloc(MAX_EXPANDED_BYTES + 1)).toString('base64') }));
    assert.throws(() => decodeReplay(pack({ ...recording, inputs: Array(MAX_TICKS + 1).fill(null) })));
});

test('replay request limits and malformed bodies', async () => {
    const { Readable } = require('node:stream');
    const { randomBytes } = require('node:crypto');
    const { readReplay, MAX_REQUEST_BYTES } = await import('../replay.mjs');
    const row = Object.fromEntries(['movement.jump', 'movement.crouch', 'movement.walk', 'movement.use', 'fire', 'reload', 'alternate', 'inspect', 'inspectHeld', 'naruKami', 'kuronamiMelee', 'ability1', 'ability1Held', 'ability2', 'ability3', 'ultimate', 'glide', 'weaponSelect'].map(k => [k, false]));
    Object.assign(row, { meleeSwingCount: 0, 'movement.forward': 0, 'movement.strafe': 0, 'movement.view.yaw': 0, 'movement.view.pitch': 0, shotView: null, zoom: null });
    const random = randomBytes(120000);
    const recording = { version: 1, seed: 1, inputs: Array.from({ length: 30000 }, (_, i) => ({ ...row, 'movement.view.yaw': random.readUInt32LE(i * 4) })) };
    const body = Buffer.from(JSON.stringify({ run: gzipSync(JSON.stringify(recording)).toString('base64') }));
    assert.ok(body.length > 128 * 1024);
    const request = (chunks, headers = {}) => Object.assign(Readable.from(chunks), { headers });
    assert.deepEqual(await readReplay(request([body])), recording);
    await assert.rejects(readReplay(request([], { 'content-length': String(MAX_REQUEST_BYTES + 1) })), { statusCode: 413 });
    await assert.rejects(readReplay(request([Buffer.alloc(MAX_REQUEST_BYTES), Buffer.alloc(1)])), { statusCode: 413 });
    await assert.rejects(readReplay(request([Buffer.from('{')])));
    await assert.rejects(readReplay(request([Buffer.from('{"run":"bad!"}')])));
});
