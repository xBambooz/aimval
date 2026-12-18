// The list and detail endpoints share this public projection. Author IDs and
// the full scene document are intentionally absent from the catalog response.
export function publicItem(row, likes) {
    return {
        shareCode: row.share_code,
        name: row.title,
        title: row.title,
        description: row.description,
        mapId: row.map_id,
        type: 'aim',
        sceneKey: `set-${row.share_code}`,
        status: row.status,
        ranked: Boolean(row.ranked),
        coach: Boolean(row.coach),
        ...(row.coach && row.author_name ? { authorName: row.author_name } : {}),
        likes,
        ...(row.liked === undefined ? {} : { liked: Boolean(row.liked) }),
        ...(row.week_likes === undefined ? {} : { weekLikeCount: row.week_likes }),
        playCount: 0,
        createTime: row.created_at,
        updateTime: row.updated_at
    };
}

// Native load_drill reads a numeric status and a scene description, whereas
// public API clients expect a moderation status string. Keep those contracts
// separate. Legacy uploads may have only a schema number and preview metadata.
export function creatorDownload(row, scene) {
    const { doc } = scene;
    const { environment, rules, meta, playerSpawn, actors, blocks, spawners } = doc;
    if (doc.schemaVersion !== 2 || !Array.isArray(actors) || !Array.isArray(blocks) ||
        !Array.isArray(spawners) || typeof meta?.id !== 'string' || typeof meta.name !== 'string' ||
        !Number.isSafeInteger(meta.seed) || !Number.isFinite(meta.createdAt) ||
        typeof environment?.skyColor !== 'string' || (environment.map ?? null) !== row.map_id ||
        ![environment.fogNear, environment.fogFar, environment.ambientIntensity,
            environment.keyLightIntensity, playerSpawn?.position?.x, playerSpawn?.position?.y,
            playerSpawn?.position?.z, playerSpawn?.yaw, rules?.duration].every(Number.isFinite) ||
        rules.duration <= 0 || rules.duration > 86400 || typeof rules.scoring !== 'string' ||
        typeof rules.fireMode !== 'string' || typeof rules.weapon !== 'string') {
        return null;
    }
    // Match Creator's classification. Native code remains the authority on the
    // detailed validity of actors, geometry and spawner references.
    const hasShooter = actors.some(actor => Array.isArray(actor?.behaviors) &&
        actor.behaviors.some(b => b?.kind === 'shooter'));
    const type = rules.moment ? 'moment' : !row.map_id ? 'basic' : hasShooter ? 'hold' : 'aim';
    const item = {
        shareCode: row.share_code, name: row.title, description: row.description,
        mapId: row.map_id, type, sceneKey: `set-${row.share_code}`, sort: 1,
        featured: false, status: 1, playCount: 0, createTime: row.created_at,
        updateTime: row.updated_at
    };
    if (Number.isFinite(rules.moment?.parSeconds)) item.parSeconds = rules.moment.parSeconds;
    return { item, scene: { ...scene, description: row.description } };
}

export function createCatalog(database, now) {
    // Keep all user input in bindings. Apply filters and sorting to the full
    // catalog, then page it. The id tiebreaker matters for bulk approvals.
    const filters = `
        FROM drills d JOIN users u ON u.discord_id = d.owner_id
        WHERE d.status = 'approved'
          AND ($ranked = 0 OR d.ranked = 1)
          AND ($map = '' OR d.map_id = $map)
          AND ($q = '' OR instr(lower(d.title), lower($q))
                       OR instr(lower(d.description), lower($q))
                       OR instr(lower(u.name), lower($q))
                       OR instr(d.share_code, lower($q))
                       OR ($code <> '' AND instr(lower(d.share_code), $code) = 1))`;
    const count = database.prepare('SELECT count(*) AS total ' + filters);
    const select = `
        SELECT d.share_code, d.title, d.description, d.map_id, d.status, d.ranked, u.coach, u.name AS author_name, d.created_at,
               d.updated_at, (SELECT count(*) FROM likes WHERE drill_id = d.id) AS likes,
               EXISTS(SELECT 1 FROM likes WHERE drill_id = d.id AND user_id = $userId) AS liked,
               (SELECT count(*) FROM likes WHERE drill_id = d.id AND created_at > $cutoff AND created_at <= $now) AS week_likes
        ${filters}`;
    const newest = 'd.updated_at DESC, d.id DESC LIMIT $limit OFFSET $offset';
    const recent = database.prepare(select + ' ORDER BY ' + newest);
    const popular = database.prepare(select + ' ORDER BY likes DESC, ' + newest);
    const weekly = database.prepare(select + ' ORDER BY week_likes DESC, likes DESC, ' + newest);
    const winner = database.prepare(`
        SELECT d.share_code, d.title, d.description, d.map_id, d.status, d.ranked, u.coach,
               u.name AS author_name, d.created_at, d.updated_at,
               (SELECT count(*) FROM likes WHERE drill_id = d.id) AS likes,
               EXISTS(SELECT 1 FROM likes WHERE drill_id = d.id AND user_id = $userId) AS liked,
               (SELECT count(*) FROM likes WHERE drill_id = d.id AND created_at > $cutoff AND created_at <= $now) AS week_likes,
               count(*) AS players_week
        FROM scores s JOIN users player ON player.discord_id = s.user_id AND player.banned_at IS NULL
        JOIN drills d ON d.id = s.drill_id AND d.status = 'approved'
        JOIN users u ON u.discord_id = d.owner_id
        WHERE coalesce(s.last_played, s.created_at) > $cutoff AND coalesce(s.last_played, s.created_at) <= $now
        GROUP BY d.id ORDER BY players_week DESC, likes DESC, d.updated_at DESC, d.id DESC LIMIT 1`);

    return ({ q, map, sort, page, pageSize, ranked, userId = null }) => {
        const code = /^(?:no\.)?([0-9a-f]{4,})$/i.exec(q);
        const params = { $q: q, $code: code ? code[1].toLowerCase() : '', $map: map, $ranked: Number(ranked ?? 0) };
        const { total } = count.get(params);
        const offset = (page - 1) * pageSize;
        const query = sort === 'popular' ? popular : sort === 'weekly' ? weekly : recent;
        const stamp = now();
        const rows = offset >= total ? [] : query.all({ ...params, $limit: pageSize, $offset: offset,
            $cutoff: new Date(stamp.getTime() - 7 * 86_400_000).toISOString(), $now: stamp.toISOString(), $userId: userId });
        const top = page === 1 && !q && !map && !Number(ranked) ? winner.get({
            $cutoff: new Date(stamp.getTime() - 7 * 86_400_000).toISOString(), $now: stamp.toISOString(), $userId: userId
        }) : null;
        return { page, pageSize, total, items: rows.map(row => publicItem(row, row.likes)),
            ...(top ? { drillOfWeek: { ...publicItem(top, top.likes), playersWeek: top.players_week } } : {}) };
    };
}
