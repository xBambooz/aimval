import { gunzipSync, gzipSync } from 'node:zlib';

export const MAX_COMPRESSED_BYTES = 4 * 1024 * 1024;
export const MAX_REQUEST_BYTES = 4 * Math.ceil(MAX_COMPRESSED_BYTES / 3) + 1024;
export const MAX_EXPANDED_BYTES = 64 * 1024 * 1024;
export const MAX_TICKS = 128 * 60 * 60;

const numbers = ['movement.forward', 'movement.strafe', 'movement.view.yaw', 'movement.view.pitch'];
const booleans = ['movement.jump', 'movement.crouch', 'movement.walk', 'movement.use', 'fire', 'reload', 'alternate', 'inspect', 'inspectHeld', 'naruKami', 'kuronamiMelee', 'ability1', 'ability1Held', 'ability2', 'ability3', 'ultimate', 'glide', 'weaponSelect'];
const rowKeys = ['meleeSwingCount', ...numbers, ...booleans, 'shotView', 'zoom'];
const exact = (value, keys) => value !== null && typeof value === 'object' && !Array.isArray(value) &&
    Object.keys(value).length === keys.length && keys.every(key => Object.hasOwn(value, key));
const integer = (value, min, max) => Number.isInteger(value) && value >= min && value <= max;
const finite = value => typeof value === 'number' && Number.isFinite(value);

export function encodeReplay(recording, expandedLimit = MAX_EXPANDED_BYTES, compressedLimit = MAX_COMPRESSED_BYTES) {
    const json = JSON.stringify(recording);
    if (Buffer.byteLength(json) > expandedLimit) throw Object.assign(new Error('Replay payload too large'), { statusCode: 413 });
    const compressed = gzipSync(json);
    if (compressed.length > compressedLimit) throw Object.assign(new Error('Replay payload too large'), { statusCode: 413 });
    return compressed.toString('base64');
}

export function decodeReplay(payload) {
    if (!exact(payload, ['run']) || typeof payload.run !== 'string' ||
        payload.run.length > 4 * Math.ceil(MAX_COMPRESSED_BYTES / 3) ||
        payload.run.length % 4 !== 0 || !/^[A-Za-z0-9+/]*={0,2}$/.test(payload.run) ||
        (payload.run.endsWith('==') && !/[AQgw]==$/.test(payload.run)) ||
        (payload.run.endsWith('=') && !payload.run.endsWith('==') && !/[AEIMQUYcgkosw048]=$/.test(payload.run))) throw new Error('Invalid replay payload');
    const compressed = Buffer.from(payload.run, 'base64');
    if (!compressed.length || compressed.length > MAX_COMPRESSED_BYTES) throw new Error('Invalid replay payload');
    let recording;
    try {
        const bytes = gunzipSync(compressed, { maxOutputLength: MAX_EXPANDED_BYTES });
        recording = JSON.parse(new TextDecoder('utf-8', { fatal: true }).decode(bytes));
    } catch {
        throw new Error('Invalid replay data');
    }
    const validVersion = (recording?.version === 1 && exact(recording, ['version', 'seed', 'inputs'])) ||
        (recording?.version === 2 && exact(recording, ['version', 'seed', 'inputs', 'agent', 'movementRuleset']) &&
            ['none', 'jett', 'neon', 'chamber', 'reyna', 'iso', 'raze'].includes(recording.agent) &&
            ['valorant', 'upstream'].includes(recording.movementRuleset));
    if (!validVersion ||
        !integer(recording.seed, 0, 0xffffffff) || !Array.isArray(recording.inputs) || !recording.inputs.length || recording.inputs.length > MAX_TICKS) throw new Error('Invalid replay recording');
    for (const row of recording.inputs) {
        if (!exact(row, rowKeys) || !integer(row.meleeSwingCount, 0, 0xffffffff) ||
            !numbers.every(key => finite(row[key])) || !booleans.every(key => typeof row[key] === 'boolean') ||
            !(row.shotView === null || (Array.isArray(row.shotView) && row.shotView.length === 2 && row.shotView.every(finite))) ||
            !(row.zoom === null || integer(row.zoom, -2147483648, 2147483647))) throw new Error('Invalid replay input');
    }
    return recording;
}

export async function readReplay(request) {
    const length = request.headers['content-length'];
    if (length !== undefined && (!/^\d+$/.test(length) || !Number.isSafeInteger(Number(length)))) throw new Error('Invalid replay payload');
    if (length !== undefined && Number(length) > MAX_REQUEST_BYTES) throw Object.assign(new Error('Replay payload too large'), { statusCode: 413 });
    const chunks = [];
    let size = 0;
    for await (const chunk of request) {
        size += chunk.length;
        if (size > MAX_REQUEST_BYTES) throw Object.assign(new Error('Replay payload too large'), { statusCode: 413 });
        chunks.push(chunk);
    }
    let payload;
    try {
        payload = JSON.parse(new TextDecoder('utf-8', { fatal: true }).decode(Buffer.concat(chunks)));
    } catch {
        throw new Error('Invalid replay payload');
    }
    return decodeReplay(payload);
}
