const { test } = require('node:test');
const assert = require('node:assert/strict');
const { gzipSync } = require('node:zlib');

test('bounded replay decoder validates recordings', async () => {
    const { decodeReplay, MAX_COMPRESSED_BYTES, MAX_EXPANDED_BYTES, MAX_TICKS } = await import('../replay.mjs');
    const row = Object.fromEntries(['movement.jump', 'movement.crouch', 'movement.walk', 'movement.use', 'fire', 'reload', 'alternate', 'inspect', 'inspectHeld', 'naruKami', 'kuronamiMelee', 'ability1', 'ability1Held', 'ability2', 'ability3', 'ultimate', 'glide', 'weaponSelect'].map(k => [k, false]));
    Object.assign(row, { meleeSwingCount: 3, 'movement.forward': 0, 'movement.strafe': 0, 'movement.view.yaw': 0, 'movement.view.pitch': 0, shotView: null, zoom: null });
    const recording = { version: 1, seed: 123, inputs: [row] };
    const pack = value => ({ run: gzipSync(JSON.stringify(value)).toString('base64') });
    assert.deepEqual(decodeReplay(pack(recording)), recording);
    assert.throws(() => decodeReplay({ run: 'not base64!' }));
    assert.throws(() => decodeReplay(pack({ ...recording, path: 'private' })));
    assert.throws(() => decodeReplay(pack({ ...recording, inputs: [{ ...row, fire: 1 }] })));
    assert.throws(() => decodeReplay(pack({ ...recording, inputs: [{ ...row, identity: 'x' }] })));
    assert.throws(() => decodeReplay({ ...pack(recording), identity: 'x' }));
    assert.throws(() => decodeReplay({ run: Buffer.alloc(MAX_COMPRESSED_BYTES + 1).toString('base64') }));
    assert.throws(() => decodeReplay({ run: gzipSync(Buffer.alloc(MAX_EXPANDED_BYTES + 1)).toString('base64') }));
    assert.throws(() => decodeReplay(pack({ ...recording, inputs: Array(MAX_TICKS + 1).fill(null) })));
});
