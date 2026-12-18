import { test } from 'node:test';
import assert from 'node:assert/strict';
import { seasonBuddies } from '../season.mjs';

test('season buddies require a qualifying ranked result', () => {
    assert.deepEqual(seasonBuddies({ ranked: true, playerCount: 30, place: 1 }), ['immortal', 'radiant']);
    for (const place of [2, 10]) {
        assert.deepEqual(seasonBuddies({ ranked: true, playerCount: 30, place }), ['immortal']);
    }
    for (const result of [
        {}, { ranked: false, playerCount: 30, place: 1 },
        { ranked: true, playerCount: 29, place: 1 },
        { ranked: true, playerCount: 30, place: 11 },
        { ranked: true, playerCount: 30, place: 0 },
        { ranked: true, playerCount: 30, place: 1.5 },
        { ranked: true, playerCount: '30', place: 1 },
        { ranked: 1, playerCount: 30, place: 1 },
    ]) assert.deepEqual(seasonBuddies(result), []);
});
