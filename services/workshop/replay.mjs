import { gunzipSync } from 'node:zlib';

export const MAX_COMPRESSED_BYTES = 4 * 1024 * 1024;
export const MAX_EXPANDED_BYTES = 64 * 1024 * 1024;
export const MAX_TICKS = 128 * 60 * 60;

const numbers = ['movement.forward', 'movement.strafe', 'movement.view.yaw', 'movement.view.pitch'];
const booleans = ['movement.jump', 'movement.crouch', 'movement.walk', 'movement.use', 'fire', 'reload', 'alternate', 'inspect', 'inspectHeld', 'naruKami', 'kuronamiMelee', 'ability1', 'ability1Held', 'ability2', 'ability3', 'ultimate', 'glide', 'weaponSelect'];
const rowKeys = ['meleeSwingCount', ...numbers, ...booleans, 'shotView', 'zoom'];
const exact = (value, keys) => value !== null && typeof value === 'object' && !Array.isArray(value) &&
    Object.keys(value).length === keys.length && keys.every(key => Object.hasOwn(value, key));
const integer = (value, min, max) => Number.isInteger(value) && value >= min && value <= max;
const finite = value => typeof value === 'number' && Number.isFinite(value);

export function decodeReplay(payload) {
    if (!exact(payload, ['run']) || typeof payload.run !== 'string' ||
        payload.run.length > 4 * Math.ceil(MAX_COMPRESSED_BYTES / 3) ||
        !/^(?:[A-Za-z0-9+/]{4})*(?:[A-Za-z0-9+/]{2}==|[A-Za-z0-9+/]{3}=)?$/.test(payload.run)) throw new Error('Invalid replay payload');
    const compressed = Buffer.from(payload.run, 'base64');
    if (!compressed.length || compressed.length > MAX_COMPRESSED_BYTES || compressed.toString('base64') !== payload.run) throw new Error('Invalid replay payload');
    let recording;
    try {
        const bytes = gunzipSync(compressed, { maxOutputLength: MAX_EXPANDED_BYTES });
        recording = JSON.parse(new TextDecoder('utf-8', { fatal: true }).decode(bytes));
    } catch {
        throw new Error('Invalid replay data');
    }
    if (!exact(recording, ['version', 'seed', 'inputs']) || recording.version !== 1 ||
        !integer(recording.seed, 0, 0xffffffff) || !Array.isArray(recording.inputs) || recording.inputs.length > MAX_TICKS) throw new Error('Invalid replay recording');
    for (const row of recording.inputs) {
        if (!exact(row, rowKeys) || !integer(row.meleeSwingCount, 0, 0xffffffff) ||
            !numbers.every(key => finite(row[key])) || !booleans.every(key => typeof row[key] === 'boolean') ||
            !(row.shotView === null || (Array.isArray(row.shotView) && row.shotView.length === 2 && row.shotView.every(finite))) ||
            !(row.zoom === null || integer(row.zoom, -2147483648, 2147483647))) throw new Error('Invalid replay input');
    }
    return recording;
}
