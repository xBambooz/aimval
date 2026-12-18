import assert from 'node:assert/strict';
import { createHash } from 'node:crypto';
import { mkdtempSync, readFileSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { DatabaseSync } from 'node:sqlite';
import test from 'node:test';
import { gzipSync, gunzipSync } from 'node:zlib';

import { createDiscordExchange } from '../discord.mjs';
import { createWorkshop } from '../workshop.mjs';

const doc = {
    schemaVersion: 2,
    meta: { id: 'studio-test', name: 'Test drill', seed: 1, createdAt: 0 },
    environment: { map: 'ascent', fogEnabled: false },
    blocks: [],
    spawners: [],
    actors: [],
    rules: { duration: 60, scoring: 'kills', weapon: 'vandal' }
};

async function start(t, options = {}) {
    const directory = mkdtempSync(join(tmpdir(), 'aimval-workshop-'));
    const workshop = createWorkshop({
        dbPath: join(directory, 'workshop.db'),
        maps: ['ascent', 'bonsai'],
        adminToken: 'fixture-admin',
        discord: {
            clientId: 'client',
            clientSecret: 'secret',
            redirectUri: 'http://127.0.0.1:7420/callback'
        },
        exchange: async ({ code }) => code === 'good-code'
            ? { id: 'discord-1', name: 'Fixture Player' }
            : null,
        ...options
    });
    await new Promise(resolve => workshop.listen(0, '127.0.0.1', resolve));
    const base = `http://127.0.0.1:${workshop.server.address().port}`;
    t.after(async () => {
        await workshop.close();
        rmSync(directory, { recursive: true, force: true });
    });
    return { workshop, base };
}

async function request(base, path, { method = 'GET', token, admin, body } = {}) {
    const response = await fetch(base + path, {
        method,
        headers: {
            ...(body ? { 'Content-Type': 'application/json' } : {}),
            ...(token ? { Authorization: `Bearer ${token}` } : {}),
            ...(admin ? { 'X-Workshop-Admin': admin } : {})
        },
        body: body ? JSON.stringify(body) : undefined
    });
    const json = await response.json();
    return { status: response.status, json, text: JSON.stringify(json), headers: response.headers };
}

async function login(base) {
    const result = await request(base, '/v1/auth/discord/exchange', {
        method: 'POST',
        body: { code: 'good-code', verifier: 'v'.repeat(43) }
    });
    assert.equal(result.status, 200);
    assert.match(result.json.token, /^[0-9a-f]{64}$/);
    return result.json.token;
}

async function publish(base, token, extra = {}) {
    return request(base, '/v1/workshop', {
        method: 'POST',
        token,
        body: { title: 'Test drill', description: 'A drill', mapId: 'ascent', doc, ...extra }
    });
}

async function published(base, token) {
    const created = await publish(base, token);
    assert.equal(created.status, 201);
    assert.match(created.json.shareCode, /^[0-9a-f]{16}$/);
    return created.json.shareCode;
}

async function approve(base, code) {
    const result = await request(base, `/v1/moderation/${code}`, {
        method: 'POST', admin: 'fixture-admin', body: { status: 'approved' }
    });
    assert.equal(result.status, 200);
}

test('health is public and reports sign in state', async t => {
    const { base } = await start(t);
    const result = await request(base, '/v1/health');
    assert.equal(result.status, 200);
    assert.deepEqual(result.json, {
        ok: true, service: 'aimval-workshop', formatVersion: 1, discordConfigured: true
    });
});

test('publishing needs sign in and a valid schema 2 document', async t => {
    const { base } = await start(t);
    assert.equal((await publish(base, '')).status, 401);
    const token = await login(base);
    const badSchema = await publish(base, token, { doc: { ...doc, schemaVersion: 1 } });
    assert.equal(badSchema.status, 400);
    const badMap = await publish(base, token, {
        doc: { ...doc, environment: { map: 'nope' } }
    });
    assert.equal(badMap.status, 400);
    const mismatch = await publish(base, token, {
        doc: { ...doc, environment: { map: 'bonsai' } }
    });
    assert.equal(mismatch.status, 400);
    const missing = await publish(base, token, { mapId: null });
    assert.equal(missing.status, 400);
    const oversized = await publish(base, token, {
        doc: { ...doc, meta: { ...doc.meta, name: 'x'.repeat(101 * 1024) } }
    });
    assert.equal(oversized.status, 413);
});

test('map IDs must be strings or null on both sides of the upload', async t => {
    const { base } = await start(t);
    const token = await login(base);
    const upload = (mapId, map) => publish(base, token, {
        mapId, doc: { ...doc, environment: { ...doc.environment, map } }
    });
    for (const [id, map] of [['', null], ['   ', null], [['ascent'], 'ascent'], [null, ['ascent']]]) {
        assert.equal((await upload(id, map)).status, 400);
    }
    assert.equal((await upload(null, null)).status, 201);
    assert.equal((await upload(undefined, undefined)).status, 201);
});

test('approved drills are public, pending ones are not', async t => {
    const { base } = await start(t);
    const token = await login(base);
    const code = await published(base, token);
    assert.equal((await publish(base, token, { shareCode: code })).status, 400);

    const pending = await request(base, '/v1/workshop?page=1');
    assert.equal(pending.json.items.length, 0);
    assert.equal((await request(base, `/v1/scenes/${code}`)).status, 404);

    await approve(base, code);
    assert.equal((await request(base, `/v1/moderation/${code}`, {
        method: 'POST', body: { status: 'approved' }
    })).status, 403);

    const list = await request(base, '/v1/workshop?page=1');
    assert.equal(list.json.items.length, 1);
    assert.equal(list.json.items[0].shareCode, code);
    assert.equal(list.json.items[0].name, 'Test drill');
    assert.equal(list.text.includes('discord-1'), false);
    assert.equal(list.text.includes('owner'), false);

    const scene = await request(base, `/v1/scenes/${code}`);
    assert.equal(scene.status, 200);
    assert.equal(scene.json.scene.authorNickname, 'Fixture Player');
    assert.match(scene.json.scene.authorUid, /^[0-9a-f]{16}$/);
    assert.notEqual(scene.json.scene.authorUid, 'discord-1');
    assert.equal(scene.json.scene.doc.schemaVersion, 2);
    assert.equal(scene.json.item.sceneKey, `set-${code}`);
});

test('downloaded JSON matches the native Creator fixture without changing the scene API', async t => {
    const fixture = JSON.parse(readFileSync(new URL(
        '../../../apps/tests/fixtures/workshop-drill.json', import.meta.url), 'utf8'));
    const { item, scene } = fixture;
    const { base, workshop } = await start(t, {
        now: () => new Date(item.createTime), newShareCode: () => item.shareCode
    });
    const token = await login(base);
    workshop.database.prepare('UPDATE users SET public_id = ?').run(scene.authorUid);
    const response = await publish(base, token, {
        title: item.name, description: item.description, doc: scene.doc, mapId: item.mapId
    });
    assert.equal(response.status, 201);
    const url = '/v1/scenes/' + response.json.shareCode;
    assert.equal((await request(base, url + '?format=drill')).status, 404);
    await approve(base, response.json.shareCode);
    const download = await request(base, url + '?format=drill');
    assert.equal(download.status, 200);
    assert.deepEqual(download.json, fixture);
    assert.equal(download.headers.get('content-disposition'),
        `attachment; filename="${item.sceneKey}.json"`);
    const detail = await request(base, url);
    assert.equal(detail.json.item.status, 'approved');
    assert.equal(detail.headers.has('content-disposition'), false);
    assert.deepEqual(detail.json.scene.doc, scene.doc);
});

test('the public browser lists approved drills and links a usable Creator download under a subpath', async t => {
    const fixture = JSON.parse(readFileSync(new URL(
        '../../../apps/tests/fixtures/workshop-drill.json', import.meta.url), 'utf8'));
    const { base } = await start(t, { mapNames: { bonsai: 'Split' } });
    const token = await login(base);
    const uploaded = await publish(base, token, {
        title: 'Focus & timing', description: 'One <circle> at a time.',
        mapId: null, doc: fixture.scene.doc
    });
    const code = uploaded.json.shareCode;
    const row = '/browse?drill=' + code;
    assert.equal((await fetch(base + row)).status, 404);
    assert.doesNotMatch(await (await fetch(base + '/browse')).text(), /Focus/);
    await approve(base, code);
    const listing = await fetch(base + '/browse?q=Focus');
    assert.equal(listing.status, 200);
    assert.match(listing.headers.get('content-type'), /^text\/html/);
    const page = await listing.text();
    assert.match(page, /Focus &amp; timing/);
    assert.match(page, /Split/);
    assert.ok(page.includes('drill=' + code));
    assert.doesNotMatch(page, /discord-1/);
    const detail = await (await fetch(base + row)).text();
    assert.match(detail, /One &lt;circle&gt; at a time/);
    assert.match(detail, /Import drill/);
    const href = detail.match(/href="(v1\/scenes\/[^"]+)"/)[1];
    assert.equal(new URL(href, base + '/aimval/workshop/browse').pathname,
        '/aimval/workshop/v1/scenes/' + code);
    assert.equal((await request(base, '/' + href)).json.item.status, 1);
    assert.match(await (await fetch(base + '/browse?q=missing')).text(), /No drills/);
});

test('the browser keeps the search on page changes and never offers an incomplete download', async t => {
    const { base, workshop } = await start(t);
    const token = await login(base);
    const code = await published(base, token);
    await approve(base, code);
    const detail = await (await fetch(base + '/browse?drill=' + code)).text();
    assert.doesNotMatch(detail, /format=drill/);
    assert.match(detail, /Preview only/);
    const query = 'q=Test&map=ascent&sort=popular';
    const seed = workshop.database.prepare(
        'INSERT INTO drills(share_code,owner_id,title,description,map_id,doc_json,doc_sha256,' +
        'status,created_at,updated_at) SELECT ?,owner_id,title,description,map_id,doc_json,doc_sha256,' +
        'status,created_at,updated_at FROM drills WHERE share_code=?');
    for (let n = 1; n <= 50; ++n) seed.run(n.toString(16).padStart(16, '0'), code);
    const first = await (await fetch(base + '/browse?' + query)).text();
    const next = first.match(/rel="next" href="([^"]+)"/)[1].replaceAll('&amp;', '&');
    const url = new URL(next, base + '/browse');
    assert.deepEqual(Object.fromEntries(url.searchParams),
        { q: 'Test', map: 'ascent', sort: 'popular', page: '2' });
    const last = await (await fetch(url)).text();
    assert.doesNotMatch(last, /rel="next"/);
    assert.match(last, /rel="prev"/);
    assert.match(last, /Page 2 of 2/);
    workshop.database.prepare('UPDATE drills SET ranked = 1').run();
    const rankedFirst = await (await fetch(base + '/browse?' + query + '&ranked=1')).text();
    assert.match(rankedFirst, /name="ranked" value="1"/);
    const rankedNext = rankedFirst.match(/rel="next" href="([^"]+)"/)[1].replaceAll('&amp;', '&');
    const rankedUrl = new URL(rankedNext, base + '/browse');
    assert.equal(rankedUrl.searchParams.get('ranked'), '1');
    assert.equal(rankedUrl.searchParams.get('page'), '2');
    assert.match(await (await fetch(rankedUrl)).text(), /Page 2 of 2/);
    const detailUrl = rankedFirst.match(/class="row" href="([^"]+)"/)[1].replaceAll('&amp;', '&');
    const rankedDetail = await (await fetch(new URL(detailUrl, base + '/browse'))).text();
    assert.match(rankedDetail, /ranked=1/);
    workshop.database.prepare('UPDATE drills SET ranked = 0 WHERE share_code = ?').run(code);
    const filtered = await (await fetch(base + '/browse?' + query + '&ranked=1')).text();
    assert.match(filtered, /50 drills/);
    assert.doesNotMatch(filtered, new RegExp('drill=' + code));
});

test('incomplete old uploads stay readable but are not offered as playable downloads', async t => {
    const { base } = await start(t);
    const code = await published(base, await login(base));
    await approve(base, code);
    assert.equal((await request(base, '/v1/scenes/' + code)).status, 200);
    assert.equal((await request(base, '/v1/scenes/' + code + '?format=drill')).status, 422);
});

test('likes toggle once per account and stay public', async t => {
    const { base } = await start(t);
    const token = await login(base);
    const code = await published(base, token);
    await approve(base, code);
    assert.equal((await request(base, `/v1/workshop/${code}/like`, {
        method: 'PUT'
    })).status, 401);
    let like = await request(base, `/v1/workshop/${code}/like`, {
        method: 'PUT', token
    });
    assert.equal(like.json.likes, 1);
    like = await request(base, `/v1/workshop/${code}/like`, { method: 'PUT', token });
    assert.equal(like.json.likes, 1);
    const publicLike = await request(base, `/v1/workshop/${code}/like`);
    assert.deepEqual(publicLike.json, { likes: 1, liked: false });
    like = await request(base, `/v1/workshop/${code}/like`, {
        method: 'DELETE', token
    });
    assert.equal(like.json.likes, 0);
});

test('catalog reports likes for the requesting account without exposing identities', async t => {
    const { base } = await start(t, {
        exchange: async ({ code }) => ({ id: `private-${code}`, name: 'Player' })
    });
    const token = await login(base);
    const second = await request(base, '/v1/auth/discord/exchange', {
        method: 'POST', body: { code: 'other', verifier: 'v'.repeat(43) }
    });
    const other = second.json.token;
    const code = await published(base, token);
    await approve(base, code);
    await request(base, `/v1/workshop/${code}/like`, { method: 'PUT', token });
    for (const [viewer, expected] of [[token, true], [other, false], [undefined, false]]) {
        const result = await request(base, '/v1/workshop?sort=weekly', { token: viewer });
        assert.equal(result.json.items[0].liked, expected);
        assert.equal(result.json.items[0].likes, 1);
        assert.equal(result.text.includes('private-'), false);
    }
    await request(base, `/v1/workshop/${code}/like`, { method: 'PUT', token: other });
    await request(base, `/v1/workshop/${code}/like`, { method: 'DELETE', token });
    assert.equal((await request(base, '/v1/workshop', { token })).json.items[0].liked, false);
    const remaining = await request(base, '/v1/workshop', { token: other });
    assert.equal(remaining.json.items[0].liked, true);
    assert.equal(remaining.json.items[0].likes, 1);
});

test('catalog filters and popularity apply before paging, including the oldest drill', async t => {
    const { base, workshop } = await start(t, { now: () => new Date('2026-01-10T00:00:00.000Z') });
    const token = await login(base);
    const seed = workshop.database.prepare(
        'INSERT INTO drills(share_code, owner_id, title, description, map_id, doc_json, ' +
        'doc_sha256, status, created_at, updated_at) VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?, ?)');
    const code = n => n.toString(16).padStart(16, '0');
    const stamp = '2026-01-01T00:00:00.000Z';
    for (let i = 1; i <= 102; i++) {
        seed.run(code(i), 'discord-1', i === 1 ? '100%_Focus' : 'Training ' + i,
            '', i === 1 ? 'bonsai' : 'ascent', JSON.stringify(doc), 'fixture',
            i === 102 ? 'pending' : 'approved', stamp, stamp);
    }
    const page = async query => {
        const result = await request(base, '/v1/workshop?' + query);
        assert.equal(result.status, 200);
        return result.json;
    };
    const codes = result => result.items.map(item => item.shareCode);
    const one = await page('page=1'), two = await page('page=2'), three = await page('page=3');
    assert.equal(one.total, 101);
    assert.deepEqual([...codes(one), ...codes(two), ...codes(three)],
        Array.from({ length: 101 }, (_, i) => code(101-i)));
    assert.equal((await page('page=4')).total, 101);
    assert.equal((await page('page=1001')).page, 1001);
    assert.deepEqual(codes(await page('q=%25_fOcUs')), [code(1)]);
    assert.deepEqual(codes(await page('q=' + code(10).toUpperCase())), [code(10)]);
    assert.equal((await page('q=fixture%20PLAYER')).total, 101);
    assert.deepEqual(codes(await page('map=bonsai')), [code(1)]);
    assert.equal((await page('map=ascent&q=focus')).total, 0);
    assert.equal((await page('map=ascent&page=3')).items.length, 0);
    workshop.database.prepare('UPDATE drills SET ranked = 1 WHERE id <= 51 OR share_code = ?')
        .run(code(102));
    const ranked = await page('ranked=1');
    assert.equal(ranked.total, 51);
    assert.deepEqual([...codes(ranked), ...codes(await page('ranked=1&page=2'))],
        Array.from({ length: 51 }, (_, i) => code(51-i)));
    assert.deepEqual(codes(await page('ranked=1&map=bonsai&q=focus&sort=popular')), [code(1)]);
    assert.equal((await page('ranked=1&page=2')).total, 51);
    assert.equal((await page('ranked=0')).total, 101);
    await request(base, '/v1/workshop/' + code(1) + '/like', { method: 'PUT', token });
    const popular = await page('sort=popular');
    assert.equal(popular.items[0].shareCode, code(1));
    assert.equal(popular.items[0].likes, 1);
    assert.equal(popular.items[1].shareCode, code(101));
    assert.equal((await page('sort=newest')).items[0].shareCode, code(101));
    assert.equal(JSON.stringify(popular).includes('discord-1'), false);
    assert.equal(JSON.stringify(popular).includes('schemaVersion'), false);
    const db = workshop.database;
    db.prepare('INSERT INTO users(discord_id, public_id, name, created_at) VALUES(?, ?, ?, ?)')
        .run('discord-2', 'public-2', 'Second', stamp);
    const addLike = db.prepare('INSERT INTO likes(user_id, drill_id, created_at) SELECT ?, id, ? FROM drills WHERE share_code = ?');
    addLike.run('discord-2', '2026-01-01T00:00:00.000Z', code(1));
    addLike.run('discord-1', '2026-01-09T00:00:00.000Z', code(2));
    addLike.run('discord-1', '2026-01-09T00:00:00.000Z', code(3));
    addLike.run('discord-1', '2026-01-09T00:00:00.000Z', code(102));
    const weekly = await page('sort=weekly');
    assert.deepEqual(codes(weekly).slice(0, 3), [code(1), code(3), code(2)]);
    assert.equal(weekly.items[0].weekLikeCount, 1);
    assert.equal(weekly.total, 101);
    assert.equal(weekly.items.length, one.items.length);
    assert.equal((await page('sort=weekly&page=3')).items.length, three.items.length);
    assert.deepEqual(codes(await page('sort=weekly&ranked=1&map=bonsai&q=focus')), [code(1)]);
    assert.equal(JSON.stringify(weekly).includes('discord-'), false);
});

test('catalog searches descriptions and explicit code prefixes within filters', async t => {
    const { base, workshop } = await start(t);
    await login(base);
    const seed = workshop.database.prepare(
        'INSERT INTO drills(share_code, owner_id, title, description, map_id, doc_json, ' +
        'doc_sha256, status, ranked, created_at, updated_at) VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)');
    const stamp = '2026-01-01T00:00:00.000Z';
    for (const [code, map, status, ranked] of [
        ['5bdf310000000001', 'ascent', 'approved', 1],
        ['5bdf310000000002', 'bonsai', 'approved', 0],
        ['5bdf310000000003', 'ascent', 'pending', 1]
    ]) seed.run(code, 'discord-1', 'Training', 'Aim 100%_precise', map,
        JSON.stringify(doc), 'fixture', status, ranked, stamp, stamp);
    const search = async query => (await request(base, '/v1/workshop?' + query)).json;
    assert.equal((await search('q=NO.5BDF31&pageSize=1')).total, 2);
    assert.equal((await search('q=no.5bdf31&ranked=1&map=ascent')).total, 1);
    assert.equal((await search('q=no.5bdf31&map=bonsai')).total, 1);
    assert.equal((await search('q=no.5bd')).total, 0);
    assert.equal((await search('q=no.5bdf31!')).total, 0);
    assert.equal((await search('q=%25_PRECISE')).total, 2);
    assert.equal((await search('q=5BDF310000000001')).total, 1);
});

test('bad page values never reach SQLite in the catalog or moderation queue', async t => {
    const { base } = await start(t);
    for (const path of ['/v1/workshop', '/v1/moderation/pending']) {
        for (const page of ['1.25', '2.5', '-1', '0', 'x', '1e309', '9007199254740991']) {
            const result = await request(base, path + '?page=' + page, { admin: 'fixture-admin' });
            assert.equal(result.status, 400, path + ' page=' + page);
        }
    }
    assert.equal((await request(base, '/v1/workshop?sort=unknown')).status, 400);
    assert.equal((await request(base, '/v1/workshop?q=' + 'a'.repeat(129))).status, 400);
});

test('a publish slot opens exactly 24 hours after upload', async t => {
    let clock = new Date('2026-01-01T00:00:00Z');
    const { base } = await start(t, { now: () => clock, maxCodesPerDay: 1 });
    const token = await login(base);
    assert.equal((await publish(base, token)).status, 201);
    clock = new Date('2026-01-01T23:59:59.999Z');
    assert.equal((await publish(base, token)).status, 429);
    clock = new Date('2026-01-02T00:00:00Z');
    assert.equal((await publish(base, token)).status, 201);
});

test('rank eligibility is independent of visibility and scores', async t => {
    const { base, workshop } = await start(t);
    const token = await login(base);
    const code = await published(base, token);
    await approve(base, code);
    const moderate = (action, admin = 'fixture-admin') => request(base, `/v1/moderation/${code}`, {
        method: 'POST', admin, body: { action }
    });
    const detail = () => request(base, `/v1/scenes/${code}`);
    assert.equal((await detail()).json.item.ranked, false);
    assert.equal((await moderate('rank', 'wrong')).status, 403);
    assert.equal((await detail()).json.item.ranked, false);
    const score = { score: 100, seconds: 42, accuracy: 0.75, killed: 30, total: 40 };
    assert.equal((await request(base, `/v1/workshop/${code}/scores`, {
        method: 'POST', token, body: score
    })).status, 200);
    assert.equal((await moderate('rank')).json.ranked, true);
    assert.equal((await detail()).json.item.ranked, true);
    assert.equal((await request(base, '/v1/workshop')).json.items[0].ranked, true);
    assert.equal(workshop.database.prepare('SELECT ranked FROM drills WHERE share_code = ?').get(code).ranked, 1);
    assert.equal((await moderate('unrank')).json.ranked, false);
    assert.equal((await detail()).json.item.ranked, false);
    assert.equal((await request(base, `/v1/workshop/${code}/scores`, { token })).json.best.score, 100);
    assert.equal((await request(base, `/v1/moderation/${code}`, {
        method: 'POST', admin: 'fixture-admin', body: { status: 'hidden' }
    })).status, 200);
    assert.equal((await moderate('rank')).json.ranked, true);
    assert.equal((await detail()).status, 404);
    assert.equal((await request(base, '/v1/workshop')).json.items.length, 0);
    await approve(base, code);
    assert.equal((await detail()).json.item.ranked, true);
    assert.equal((await request(base, `/v1/workshop/${code}/scores`, { token })).json.best.score, 100);
});

test('coach status follows the author and requires moderation', async t => {
    const { base, workshop } = await start(t);
    const token = await login(base);
    const code = await published(base, token);
    await approve(base, code);
    const db = workshop.database;
    db.prepare("INSERT INTO users(discord_id, public_id, name, created_at) VALUES('other', 'other', 'Other', '2020')").run();
    db.prepare("INSERT INTO drills(share_code, owner_id, title, description, map_id, doc_json, doc_sha256, status, created_at, updated_at) SELECT 'abcdef12', owner_id, title, description, map_id, doc_json, doc_sha256, status, created_at, updated_at FROM drills WHERE share_code = ?").run(code);
    db.prepare("INSERT INTO drills(share_code, owner_id, title, description, map_id, doc_json, doc_sha256, status, created_at, updated_at) SELECT 'abcdef13', 'other', title, description, map_id, doc_json, doc_sha256, status, created_at, updated_at FROM drills WHERE share_code = ?").run(code);
    const moderate = (action, admin = 'fixture-admin') => request(base, `/v1/moderation/${code}`, { method: 'POST', admin, body: { action } });
    assert.equal((await moderate('coach', 'wrong')).status, 403);
    assert.equal((await moderate('coach')).json.coach, true);
    let items = (await request(base, '/v1/workshop')).json.items;
    assert.equal(items.find(item => item.shareCode === code).coach, true);
    assert.equal(items.find(item => item.shareCode === 'abcdef12').coach, true);
    assert.equal(items.find(item => item.shareCode === 'abcdef13').coach, false);
    assert.equal(items.find(item => item.shareCode === code).authorName, 'Fixture Player');
    assert.equal(items.find(item => item.shareCode === 'abcdef12').authorName, 'Fixture Player');
    assert.equal('authorName' in items.find(item => item.shareCode === 'abcdef13'), false);
    assert.equal(JSON.stringify(items).includes('discord-1'), false);
    assert.equal(JSON.stringify(items).includes('Other'), false);
    assert.equal((await request(base, `/v1/scenes/${code}`)).json.item.coach, true);
    assert.equal((await moderate('uncoach')).json.coach, false);
    items = (await request(base, '/v1/workshop')).json.items;
    assert.equal(items.find(item => item.shareCode === 'abcdef12').coach, false);
    assert.equal('authorName' in items.find(item => item.shareCode === code), false);
    assert.equal('authorName' in items.find(item => item.shareCode === 'abcdef12'), false);
});

test('existing databases migrate ranked eligibility and retain it across restarts', async t => {
    const directory = mkdtempSync(join(tmpdir(), 'aimval-workshop-migration-'));
    const dbPath = join(directory, 'workshop.db');
    t.after(() => rmSync(directory, { recursive: true, force: true }));
    let workshop = createWorkshop({ dbPath });
    await workshop.close();
    const database = new DatabaseSync(dbPath);
    database.exec('ALTER TABLE drills DROP COLUMN ranked');
    database.exec(`INSERT INTO users(discord_id, public_id, name, created_at)
        VALUES('user', 'public', 'Player', 'today');
        INSERT INTO drills(share_code, owner_id, title, description, doc_json, doc_sha256,
            status, created_at, updated_at)
        VALUES('code', 'user', 'Drill', '', '{}', 'hash', 'approved', 'today', 'today')`);
    database.close();
    workshop = createWorkshop({ dbPath });
    assert.equal(workshop.database.prepare('PRAGMA table_info(drills)').all()
        .find(column => column.name === 'ranked').dflt_value, '0');
    assert.equal(workshop.database.prepare('SELECT ranked FROM drills').get().ranked, 0);
    workshop.database.exec('UPDATE drills SET ranked = 1');
    await workshop.close();
    workshop = createWorkshop({ dbPath });
    assert.equal(workshop.database.prepare('PRAGMA table_info(drills)').all()
        .filter(column => column.name === 'ranked').length, 1);
    assert.equal(workshop.database.prepare('SELECT ranked FROM drills').get().ranked, 1);
    await workshop.close();
});

test('drill of the week counts recent distinct unbanned players and breaks ties by likes', async t => {
    let time = new Date('2026-01-01T00:00:00.000Z');
    const { base, workshop } = await start(t, { now: () => time });
    const token = await login(base);
    const first = await published(base, token);
    const second = await published(base, token);
    await approve(base, first);
    await approve(base, second);
    const score = { score: 100, seconds: 42, accuracy: 0.75, killed: 30, total: 40 };
    const submit = (code, body) => request(base, `/v1/workshop/${code}/scores`, { method: 'POST', token, body });
    await submit(first, score);
    time = new Date('2026-01-08T00:00:00.000Z');
    await submit(first, { ...score, score: 50 });
    await submit(second, score);
    const db = workshop.database;
    db.prepare('INSERT INTO likes(user_id, drill_id, created_at) SELECT ?, id, ? FROM drills WHERE share_code = ?')
        .run('discord-1', time.toISOString(), second);
    db.prepare('UPDATE users SET coach = 1 WHERE discord_id = ?').run('discord-1');
    const catalog = async (query = '') => (await request(base, `/v1/workshop${query}`)).json;
    let result = await catalog();
    assert.equal(result.drillOfWeek.shareCode, second);
    assert.equal(result.drillOfWeek.playersWeek, 1);
    assert.equal(result.drillOfWeek.authorName, 'Fixture Player');
    assert.equal((await catalog('?q=Test')).drillOfWeek, undefined);
    assert.equal((await catalog('?page=2')).drillOfWeek, undefined);
    await request(base, `/v1/moderation/${second}`, { method: 'POST', admin: 'fixture-admin', body: { status: 'hidden' } });
    result = await catalog();
    assert.equal(result.drillOfWeek.shareCode, first);
    assert.equal(result.drillOfWeek.playersWeek, 1);
    assert.equal((await request(base, `/v1/workshop/${first}/scores`, { token })).json.best.score, 100);
    db.prepare('UPDATE users SET banned_at = ? WHERE discord_id = ?').run(time.toISOString(), 'discord-1');
    assert.equal((await catalog()).drillOfWeek, undefined);
    db.prepare('UPDATE users SET banned_at = NULL WHERE discord_id = ?').run('discord-1');
    time = new Date('2026-01-15T00:00:00.000Z');
    assert.equal((await catalog()).drillOfWeek, undefined);
});

test('leaderboards keep the best score and reject invalid values', async t => {
    const { base } = await start(t);
    const token = await login(base);
    const code = await published(base, token);
    await approve(base, code);
    const score = {
        score: 100, seconds: 42, accuracy: 0.75, killed: 30, total: 40
    };
    const submit = await request(base, `/v1/workshop/${code}/scores`, {
        method: 'POST', token, body: score
    });
    assert.equal(submit.status, 200);
    assert.equal(submit.json.best.score, 100);
    const worse = await request(base, `/v1/workshop/${code}/scores`, {
        method: 'POST', token, body: { ...score, score: 50, seconds: 10 }
    });
    assert.equal(worse.json.best.score, 100);
    const better = await request(base, `/v1/workshop/${code}/scores`, {
        method: 'POST', token, body: { ...score, score: 200, seconds: 39 }
    });
    assert.equal(better.json.best.score, 200);
    for (const bad of [
        { ...score, score: Number.NaN },
        { ...score, accuracy: 2 },
        { ...score, killed: 41 },
        { ...score, seconds: -1 },
        { ...score, total: 2.5 }
    ]) {
        const result = await request(base, `/v1/workshop/${code}/scores`, {
            method: 'POST', token, body: bad
        });
        assert.equal(result.status, 400);
    }
    const board = await request(base, `/v1/workshop/${code}/scores`, { token });
    assert.equal(board.json.top.length, 1);
    assert.equal(board.json.top[0].score, 200);
    assert.equal(board.json.best.score, 200);
});

test('rolling scores expire at 14 days and preserve all-time best', async t => {
    let time = Date.parse('2026-01-01T00:00:00.000Z');
    const { base } = await start(t, { now: () => new Date(time), exchange: async ({ code }) => ({ id: code, name: code }) });
    const token = await login(base);
    const code = await published(base, token);
    await approve(base, code);
    const path = `/v1/workshop/${code}/scores`;
    const submit = body => request(base, path, { method: 'POST', token, body });
    const score = { score: 100.4, seconds: 42.004, accuracy: 0.75, killed: 30, total: 40 };
    await submit(score);
    time += 13 * 86_400_000;
    await submit({ ...score, score: 100.49, seconds: 42.003 });
    let board = await request(base, `${path}?period=rolling&limit=5`, { token });
    assert.equal(board.json.best.score, 100);
    assert.equal(board.json.best.seconds, 42);
    assert.equal(board.json.best.rank, 1);
    assert.equal(board.json.playerCount, 1);
    time += 86_400_000;
    board = await request(base, `${path}?period=rolling`, { token });
    assert.equal(board.json.playerCount, 0);
    assert.equal(board.json.best, null);
    const result = await submit({ ...score, score: 50 });
    assert.equal(result.json.best.score, 100.49);
    assert.equal(result.json.rollingBest.score, 50);
    assert.equal(result.json.rollingBest.createdUtc, new Date(time).toISOString());
    assert.equal(result.json.serverUtc, new Date(time).toISOString());
    assert.deepEqual(Object.keys(result.json.rollingBest).sort(),
        ['accuracy', 'createdUtc', 'killed', 'name', 'score', 'seconds', 'total'].sort());
    const other = (await request(base, '/v1/auth/discord/exchange', {
        method: 'POST', body: { code: 'other', verifier: 'v'.repeat(43) }
    })).json.token;
    const otherResult = await request(base, path, { method: 'POST', token: other, body: { ...score, score: 25 } });
    assert.equal(otherResult.json.rollingBest.name, 'other');
    assert.equal(otherResult.json.rollingBest.score, 25);
    board = await request(base, `${path}?period=rolling`, { token });
    assert.equal(board.json.best.score, 50);
    assert.equal((await request(base, path, { token })).json.best.score, 100.49);
    assert.equal((await request(base, `${path}?period=rolling&limit=4`)).status, 400);
});

test('boards aggregate approved rolling scores without exposing identifiers', async t => {
    let time = Date.parse('2026-01-01T00:00:00Z');
    const { base } = await start(t, { now: () => new Date(time), exchange: async ({ code }) => ({ id: code, name: code }) });
    const tokens = [];
    for (const code of ['player1', 'player2']) {
        tokens.push((await request(base, '/v1/auth/discord/exchange', {
            method: 'POST', body: { code, verifier: 'v'.repeat(43) }
        })).json.token);
    }
    const codes = [];
    for (let i = 0; i < 3; i++) codes.push(await published(base, tokens[0]));
    for (const code of codes) await approve(base, code);
    const score = { score: 100, seconds: 10, accuracy: 0.5, killed: 1, total: 2 };
    for (const code of codes) {
        await request(base, `/v1/workshop/${code}/scores`, { method: 'POST', token: tokens[0], body: score });
    }
    await request(base, `/v1/workshop/${codes[0]}/scores`, { method: 'POST', token: tokens[1], body: { ...score, score: 200 } });
    await request(base, `/v1/moderation/${codes[2]}`, { method: 'POST', admin: 'fixture-admin', body: { status: 'rejected' } });
    const anonymous = (await request(base, '/v1/boards')).json;
    assert.deepEqual(Object.keys(anonymous.boards).sort(), codes.slice(0, 2).sort());
    assert.deepEqual(anonymous.mine, {});
    assert.equal(anonymous.days, 14);
    assert.equal(anonymous.boards[codes[0]].players, 2);
    assert.equal(anonymous.boards[codes[0]].leader.name, 'player2');
    assert.equal(anonymous.boards[codes[0]].leader.score, 200);
    const own = (await request(base, '/v1/boards', { token: tokens[0] })).json;
    assert.equal(own.mine[codes[0]].rank, 2);
    assert.equal(own.mine[codes[0]].name, 'player1');
    assert.equal(own.mine[codes[1]].rank, 1);
    const other = (await request(base, '/v1/boards', { token: tokens[1] })).json;
    assert.equal(other.mine[codes[0]].rank, 1);
    assert.equal(other.mine[codes[0]].name, 'player2');
    assert.deepEqual(Object.keys(other.mine), [codes[0]]);
    for (const result of [anonymous, own, other]) {
        for (const row of [...Object.values(result.boards).map(board => board.leader), ...Object.values(result.mine)]) {
            assert.deepEqual(Object.keys(row).sort(), (row.rank ?
                ['accuracy', 'createdUtc', 'killed', 'name', 'rank', 'score', 'seconds', 'total'] :
                ['accuracy', 'createdUtc', 'killed', 'name', 'score', 'seconds', 'total']).sort());
        }
    }
    time += 14 * 86_400_000 - 1;
    assert.equal((await request(base, '/v1/boards')).json.boards[codes[0]].players, 2);
    time++;
    const expired = (await request(base, '/v1/boards', { token: tokens[0] })).json;
    assert.deepEqual(expired.boards, {});
    assert.deepEqual(expired.mine, {});
});

test('rolling leaderboard ranks rounded scores and leaves likes unchanged', async t => {
    const { base } = await start(t, { exchange: async ({ code }) => ({ id: code, name: code }) });
    const tokens = [];
    for (let i = 0; i < 6; i++) {
        const result = await request(base, '/v1/auth/discord/exchange', {
            method: 'POST', body: { code: `player${i}`, verifier: 'v'.repeat(43) }
        });
        tokens.push(result.json.token);
    }
    const code = await published(base, tokens[0]);
    await approve(base, code);
    const path = `/v1/workshop/${code}/scores`;
    for (let i = 0; i < tokens.length; i++) {
        await request(base, path, { method: 'POST', token: tokens[i], body: {
            score: 100.4, seconds: i < 2 ? 10.001 : 11 + i,
            accuracy: 0.5, killed: 1, total: 2
        } });
    }
    await request(base, path, { method: 'POST', token: tokens[2], body: {
        score: 100.49, seconds: 9.994, accuracy: 0.9, killed: 2, total: 2
    } });
    const board = (await request(base, `${path}?period=rolling`, { token: tokens[5] })).json;
    assert.equal(board.playerCount, 6);
    assert.deepEqual(board.top.map(row => row.name), ['player2', 'player0', 'player1', 'player3', 'player4']);
    assert.equal(board.best.rank, 6);
    assert.equal(board.top[0].seconds, 9.99);
    assert.equal(board.top[0].score, 100);
    assert.equal('user_id' in board.top[0], false);
    assert.equal('playerCount' in board.top[0], false);
    assert.deepEqual((await request(base, `/v1/workshop/${code}/like?period=rolling`, { token: tokens[0] })).json,
        { likes: 0, liked: false });
});

test('session identity requires an active unbanned session', async t => {
    const { base, workshop } = await start(t);
    assert.equal((await request(base, '/v1/auth/session')).status, 401);
    const token = await login(base);
    const session = await request(base, '/v1/auth/session', { token });
    assert.equal(session.status, 200);
    assert.deepEqual(session.json, { user: { id: 'discord-1', name: 'Fixture Player' } });
    assert.equal(session.headers.get('cache-control'), 'no-store');
    workshop.database.prepare('UPDATE users SET banned_at = ? WHERE discord_id = ?')
        .run(new Date().toISOString(), 'discord-1');
    assert.equal((await request(base, '/v1/auth/session', { token })).status, 403);
    workshop.database.prepare('UPDATE users SET banned_at = NULL WHERE discord_id = ?').run('discord-1');
    workshop.database.prepare('UPDATE sessions SET expires_at = ?').run('2000-01-01T00:00:00.000Z');
    assert.equal((await request(base, '/v1/auth/session', { token })).status, 401);
    const activeToken = await login(base);
    await request(base, '/v1/auth/logout', { method: 'POST', token: activeToken });
    assert.equal((await request(base, '/v1/auth/session', { token: activeToken })).status, 401);
});

test('daily publish quota and logout invalidate access', async t => {
    const { base } = await start(t, { maxCodesPerDay: 2 });
    const token = await login(base);
    assert.equal((await publish(base, token)).status, 201);
    assert.equal((await publish(base, token)).status, 201);
    assert.equal((await publish(base, token)).status, 429);
    await request(base, '/v1/auth/logout', { method: 'POST', token });
    assert.equal((await publish(base, token)).status, 401);
});

test('the authorize URL uses PKCE and the configured redirect', async t => {
    const { base } = await start(t);
    const result = await request(base,
        '/v1/auth/discord/url?state=' + 's'.repeat(20) + '&challenge=' + 'c'.repeat(43));
    assert.equal(result.status, 200);
    const url = new URL(result.json.url);
    assert.equal(url.origin, 'https://discord.com');
    assert.equal(url.searchParams.get('client_id'), 'client');
    assert.equal(url.searchParams.get('code_challenge_method'), 'S256');
    assert.equal(url.searchParams.get('redirect_uri'), 'http://127.0.0.1:7420/callback');
    assert.equal(url.searchParams.get('scope'), 'identify');
});

test('the rate limit uses the nginx client address behind loopback', async t => {
    const { base } = await start(t, { addressRate: 1 });
    const call = address => fetch(`${base}/v1/health`, {
        headers: { 'X-Real-IP': address }
    });
    assert.equal((await call('203.0.113.5')).status, 200);
    assert.equal((await call('203.0.113.5')).status, 429);
    assert.equal((await call('203.0.113.6')).status, 200);
});

test('sessions store only a hash and expire', async t => {
    let clock = new Date('2026-01-01T00:00:00Z');
    const { base, workshop } = await start(t, { now: () => clock });
    const token = await login(base);
    const row = workshop.database.prepare('SELECT token_hash FROM sessions').get();
    assert.equal(row.token_hash, createHash('sha256').update(token).digest('hex'));
    assert.notEqual(row.token_hash, token);
    clock = new Date('2026-02-05T00:00:00Z');
    assert.equal((await publish(base, token)).status, 401);
});

test('moderators see pending drills and can ban and unban', async t => {
    const { base } = await start(t);
    const token = await login(base);
    const code = await published(base, token);

    assert.equal((await request(base, '/v1/moderation/pending')).status, 403);
    const pending = await request(base, '/v1/moderation/pending', { admin: 'fixture-admin' });
    assert.equal(pending.status, 200);
    assert.equal(pending.json.total, 1);
    assert.equal(pending.json.items[0].shareCode, code);
    assert.equal(pending.json.items[0].title, 'Test drill');
    assert.equal(pending.json.items[0].author.name, 'Fixture Player');
    assert.match(pending.json.items[0].author.uid, /^[0-9a-f]{16}$/);
    assert.equal(pending.text.includes('discord-1'), false);
    const uid = pending.json.items[0].author.uid;

    await approve(base, code);
    assert.equal((await request(base, '/v1/moderation/pending', {
        admin: 'fixture-admin'
    })).json.total, 0);

    const score = { score: 1, seconds: 1, accuracy: 1, killed: 1, total: 1 };
    assert.equal((await request(base, `/v1/moderation/users/${uid}/ban`, {
        method: 'POST', admin: 'fixture-admin'
    })).json.banned, true);
    assert.equal((await publish(base, token)).status, 403);
    assert.equal((await request(base, `/v1/workshop/${code}/like`, {
        method: 'PUT', token
    })).status, 403);
    assert.equal((await request(base, `/v1/workshop/${code}/scores`, {
        method: 'POST', token, body: score
    })).status, 403);

    assert.equal((await request(base, `/v1/moderation/users/${uid}/unban`, {
        method: 'POST', admin: 'fixture-admin'
    })).json.banned, false);
    assert.equal((await publish(base, token)).status, 201);
    assert.equal((await request(base, '/v1/moderation/users/0000000000000000/ban', {
        method: 'POST', admin: 'fixture-admin'
    })).status, 404);
});

test('the server assigns share codes and retries a collision', async t => {
    const sequence = ['aaaaaaaaaaaaaaaa', 'aaaaaaaaaaaaaaaa', 'bbbbbbbbbbbbbbbb'];
    let calls = 0;
    const { base } = await start(t, {
        newShareCode: () => sequence[Math.min(calls++, sequence.length - 1)]
    });
    const token = await login(base);
    const first = await published(base, token);
    const second = await published(base, token);
    assert.equal(first, 'aaaaaaaaaaaaaaaa');
    assert.equal(second, 'bbbbbbbbbbbbbbbb');
    assert.notEqual(first, second);
    assert.equal((await publish(base, token, {
        shareCode: '0123456789abcdef'
    })).status, 400);
});

test('Discord calls stop after the timeout', async () => {
    let aborted = false;
    const exchange = createDiscordExchange({
        clientId: 'client',
        clientSecret: 'secret',
        timeoutMs: 20,
        fetchImpl: (url, init) => new Promise((resolve, reject) => {
            assert.ok(init.signal instanceof AbortSignal);
            init.signal.addEventListener('abort', () => {
                aborted = true;
                const error = new Error('aborted');
                error.name = 'AbortError';
                reject(error);
            });
        })
    });
    const account = await exchange({
        code: 'good-code',
        verifier: 'v'.repeat(43),
        redirectUri: 'http://127.0.0.1:7420/callback'
    });
    assert.equal(account, null);
    assert.equal(aborted, true);
});

test('a banned account cannot publish, like or score', async t => {
    const { base, workshop } = await start(t);
    const token = await login(base);
    const code = await published(base, token);
    await approve(base, code);
    workshop.database.prepare('UPDATE users SET banned_at = ? WHERE discord_id = ?')
        .run(new Date().toISOString(), 'discord-1');
    assert.equal((await publish(base, token)).status, 403);
    assert.equal((await request(base, `/v1/workshop/${code}/like`, {
        method: 'PUT', token
    })).status, 403);
    assert.equal((await request(base, `/v1/workshop/${code}/scores`, {
        method: 'POST', token,
        body: { score: 1, seconds: 1, accuracy: 1, killed: 1, total: 1 }
    })).status, 403);
});

test('the publish quota resets after a day', async t => {
    let clock = new Date('2026-01-01T00:00:00Z');
    const { base } = await start(t, { maxCodesPerDay: 1, now: () => clock });
    const token = await login(base);
    assert.equal((await publish(base, token)).status, 201);
    assert.equal((await publish(base, token)).status, 429);
    clock = new Date('2026-01-02T01:00:00Z');
    assert.equal((await publish(base, token)).status, 201);
});

test('ranked seasons keep independent bests across the seven day boundary', async t => {
    let time = Date.parse('2026-01-01T00:00:00Z');
    let nextUser = 0;
    const { base, workshop } = await start(t, { seasonStart: '2026-01-01T00:00:00Z', now: () => new Date(time),
        exchange: async () => ({ id: String(++nextUser), name: String(nextUser) }) });
    const token = await login(base, 'one');
    const other = await login(base, 'two');
    const code = await published(base, token);
    await approve(base, code);
    const score = { score: 100.4, seconds: 42.004, accuracy: 0.75, killed: 30, total: 40 };
    const submit = (who, value = score) => request(base, `/v1/workshop/${code}/scores`, { method: 'POST', token: who, body: value });
    assert.equal((await submit(token)).json.seasonBest, null);
    assert.equal(workshop.database.prepare('SELECT COUNT(*) AS n FROM season_scores').get().n, 0);
    await request(base, `/v1/moderation/${code}`, { method: 'POST', admin: 'fixture-admin', body: { action: 'rank' } });
    assert.deepEqual((await submit(token)).json.seasonBest, { score: 100, seconds: 42 });
    await submit(other, { ...score, score: 99 });
    await submit(token, { ...score, score: 99 });
    let session = (await request(base, '/v1/auth/session', { token })).json.user;
    assert.deepEqual(session.season.best, { place: 1, players: 2 });
    assert.equal(session.season.index, 0);
    time += 604800000;
    session = (await request(base, '/v1/auth/session', { token })).json.user;
    assert.equal(session.season.index, 1);
    assert.equal(session.season.best, null);
    assert.deepEqual(session.buddies, []);
    assert.deepEqual((await submit(token, { ...score, score: 90 })).json.seasonBest, { score: 90, seconds: 42 });
    await submit(other);
    assert.deepEqual((await request(base, '/v1/auth/session', { token })).json.user.season.best, { place: 2, players: 2 });
    assert.deepEqual((await request(base, '/v1/auth/session', { token: other })).json.user.season.best, { place: 1, players: 2 });
});

test('season awards are private and persist after the boundary', async t => {
    let time = Date.parse('2025-12-31T00:00:00Z');
    let nextUser = 0;
    const { base } = await start(t, { seasonStart: '2026-01-01T00:00:00Z', now: () => new Date(time),
        exchange: async () => ({ id: `private-${++nextUser}`, name: `Player ${nextUser}` }) });
    const tokens = [];
    for (let i = 0; i < 30; i++) tokens.push(await login(base));
    const code = await published(base, tokens[0]);
    await approve(base, code);
    await request(base, `/v1/moderation/${code}`, { method: 'POST', admin: 'fixture-admin', body: { action: 'rank' } });
    const submit = (token, score) => request(base, `/v1/workshop/${code}/scores`, {
        method: 'POST', token, body: { score, seconds: 10, accuracy: 1, killed: 1, total: 1 }
    });
    const pre = await submit(tokens[0], 1000);
    const board = token => request(base, `/v1/workshop/${code}/scores?period=rolling`, { token });
    assert.equal('season' in (await board(tokens[0])).json, false);
    assert.equal(pre.json.seasonBest, null);
    assert.equal(pre.json.seasonEndsUtc, '2026-01-01T00:00:00.000Z');
    const before = (await request(base, '/v1/auth/session', { token: tokens[0] })).json.user.season;
    assert.equal(before.index, -1);
    assert.equal(before.startsAt, '2026-01-01T00:00:00.000Z');
    time = Date.parse('2026-01-01T00:00:00Z');
    for (let i = 0; i < 30; i++) {
        const result = await submit(tokens[i], 100 - i);
        assert.deepEqual(result.json.seasonBest, { score: 100 - i, seconds: 10 });
        assert.equal(result.json.seasonEndsUtc, '2026-01-08T00:00:00.000Z');
        assert.doesNotMatch(result.text, /private-/);
    }
    const standings = (await board(tokens[29])).json.season;
    assert.equal(standings.index, 0);
    assert.equal(standings.endsAt, '2026-01-08T00:00:00.000Z');
    assert.equal(standings.minPlayers, 30);
    assert.equal(standings.playerCount, 30);
    assert.equal(standings.top.length, 5);
    assert.equal(standings.best.rank, 30);
    assert.deepEqual(Object.keys(standings.best).sort(), ['createdUtc', 'name', 'rank', 'score', 'seconds']);
    assert.equal((await board(tokens[0])).json.season.best.rank, 1);
    const anonymous = await board();
    assert.equal(anonymous.json.season.best, null);
    assert.doesNotMatch(JSON.stringify(anonymous.json.season), /private-|accuracy|run/);
    assert.equal('season' in (await request(base, `/v1/workshop/${code}/scores`)).json, false);
    const session = async i => (await request(base, '/v1/auth/session', { token: tokens[i] })).json.user;
    assert.deepEqual((await session(0)).buddies, []);
    time += 604800000;
    assert.deepEqual((await board(tokens[0])).json.season, { index: 1, endsAt: '2026-01-15T00:00:00.000Z',
        minPlayers: 30, playerCount: 0, top: [], best: null });
    assert.deepEqual((await session(0)).buddies.map(b => b.id).sort(), ['immortal', 'radiant']);
    assert.deepEqual((await session(9)).buddies.map(b => b.id), ['immortal']);
    assert.deepEqual((await session(10)).buddies, []);
    time += 604800000;
    assert.deepEqual((await session(0)).buddies.map(b => b.id).sort(), ['immortal', 'radiant']);
    assert.deepEqual((await session(10)).buddies, []);
});

test('season standings are omitted when disabled or unranked', async t => {
    const { base } = await start(t);
    const token = await login(base);
    const code = await published(base, token);
    await approve(base, code);
    const path = `/v1/workshop/${code}/scores?period=rolling`;
    assert.equal('season' in (await request(base, path)).json, false);
    await request(base, `/v1/moderation/${code}`, { method: 'POST', admin: 'fixture-admin', body: { action: 'rank' } });
    assert.equal('season' in (await request(base, path)).json, false);
    const active = await start(t, { seasonStart: '2026-01-01T00:00:00Z', now: () => new Date('2026-01-02T00:00:00Z') });
    const activeToken = await login(active.base);
    const unranked = await published(active.base, activeToken);
    await approve(active.base, unranked);
    assert.equal('season' in (await request(active.base, `/v1/workshop/${unranked}/scores?period=rolling`)).json, false);
});

test('ranked run tickets protect recordings and standings', async t => {
    let time = Date.parse('2026-01-01T00:00:00Z');
    let nextUser = 0;
    const { base } = await start(t, { now: () => new Date(time),
        exchange: async () => ({ id: `run-${++nextUser}`, name: `Player ${nextUser}` }) });
    const token = await login(base);
    const other = await login(base);
    const code = await published(base, token);
    await approve(base, code);
    await request(base, `/v1/moderation/${code}`, { method: 'POST', admin: 'fixture-admin', body: { action: 'rank' } });
    const submit = score => request(base, `/v1/workshop/${code}/scores`, {
        method: 'POST', token, body: { score, seconds: 10, accuracy: 1, killed: 1, total: 1 }
    });
    const row = Object.fromEntries(['movement.jump', 'movement.crouch', 'movement.walk', 'movement.use', 'fire', 'reload', 'alternate', 'inspect', 'inspectHeld', 'naruKami', 'kuronamiMelee', 'ability1', 'ability1Held', 'ability2', 'ability3', 'ultimate', 'glide', 'weaponSelect'].map(k => [k, false]));
    Object.assign(row, { meleeSwingCount: 3, 'movement.forward': 0, 'movement.strafe': 0, 'movement.view.yaw': 0, 'movement.view.pitch': 0, shotView: null, zoom: null });
    const recording = { version: 1, seed: 123, inputs: [row] };
    const run = gzipSync(JSON.stringify(recording)).toString('base64');
    const upload = async (who, ticket) => {
        const response = await fetch(`${base}/v1/workshop/${code}/run`, { method: 'POST',
            headers: { Authorization: `Bearer ${who}`, 'X-Run-Ticket': ticket, 'Content-Type': 'application/json' },
            body: JSON.stringify({ run }) });
        return { status: response.status, json: await response.json() };
    };
    const rejected = result => assert.ok(result.status >= 400 && result.status < 500, `status ${result.status}`);
    const first = (await submit(100)).json.runTicket;
    assert.ok(first);
    rejected(await upload(other, first));
    const second = (await submit(101)).json.runTicket;
    assert.ok(second);
    rejected(await upload(token, first));
    assert.deepEqual((await upload(token, second)).json, { kept: true });
    rejected(await upload(token, second));
    const saved = await request(base, `/v1/workshop/${code}/run?place=1`);
    assert.equal(saved.status, 200);
    assert.deepEqual(JSON.parse(gunzipSync(Buffer.from(saved.json.gz, 'base64'))), recording);
    const board = await request(base, `/v1/workshop/${code}/scores?period=rolling`);
    assert.equal(board.json.top[0].run, true);
    assert.doesNotMatch(board.text, /runTicket|run-ticket/);
    assert.ok(!board.text.includes(second));
    const expired = (await submit(102)).json.runTicket;
    assert.ok(expired);
    const watch = () => request(base, `/v1/workshop/${code}/run?place=1`);
    assert.equal((await watch()).status, 404);
    const runnerUp = await request(base, `/v1/workshop/${code}/scores`, {
        method: 'POST', token: other, body: { score: 99, seconds: 10, accuracy: 1, killed: 1, total: 1 }
    });
    time += 14 * 86_400_000 - 1;
    assert.equal((await upload(other, runnerUp.json.runTicket)).status, 200);
    const watchSecond = () => request(base, `/v1/workshop/${code}/run?place=2`);
    assert.equal((await watchSecond()).status, 200);
    time += 1;
    assert.equal((await watchSecond()).status, 404);
    rejected(await upload(token, expired));
    const hidden = (await submit(103)).json.runTicket;
    assert.ok(hidden);
    assert.equal((await request(base, `/v1/moderation/${code}`, {
        method: 'POST', admin: 'fixture-admin', body: { status: 'hidden' }
    })).status, 200);
    rejected(await upload(token, hidden));
});
