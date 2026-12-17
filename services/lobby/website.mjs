import { readFileSync } from 'node:fs';
import { supportedAgents } from './community.mjs';

const prefix = '/aimval/lobby';
const images = '/aimval/images';
const assets = new Map(['site.css', 'site.js', 'profile.js'].map(name =>
    [name, readFileSync(new URL(name, import.meta.url))]));
const escape = value => String(value).replaceAll('&', '&amp;').replaceAll('<', '&lt;')
    .replaceAll('>', '&gt;').replaceAll('"', '&quot;');
const percent = row => row.hits ? (100 * row.headshots / row.hits).toFixed(1) + '%' : 'N/A';
const avatars = { Compass: 'M12 2L20 20L12 16L4 20Z', Orbit: 'M12 2A10 10 0 1 0 12 22A10 10 0 1 0 12 2M1 19L23 5',
    Summit: 'M2 19L12 4L22 19ZM7 12L12 14L17 12', Bolt: 'M14 1L4 14H11L10 23L20 9H13Z' };
const icon = name => `<svg class="i" aria-hidden="true"><use href="${images}/ui.svg?v=3#${name}"></use></svg>`;
const discord = `<svg class="i" viewBox="0 0 24 24" aria-hidden="true"><path fill="currentColor" stroke="none" d="M20.32 4.37a19.8 19.8 0 0 0-4.89-1.52.07.07 0 0 0-.08.04c-.21.38-.44.87-.61 1.25a18.27 18.27 0 0 0-5.49 0 12.64 12.64 0 0 0-.62-1.25.08.08 0 0 0-.08-.04 19.74 19.74 0 0 0-4.88 1.52.07.07 0 0 0-.03.03C.53 9.05-.32 13.58.1 18.06a.08.08 0 0 0 .03.06 19.9 19.9 0 0 0 5.99 3.03.08.08 0 0 0 .08-.03c.46-.63.87-1.3 1.23-1.99a.08.08 0 0 0-.04-.11 13.1 13.1 0 0 1-1.87-.89.08.08 0 0 1-.01-.13l.37-.29a.07.07 0 0 1 .08-.01c3.93 1.79 8.18 1.79 12.06 0a.07.07 0 0 1 .08.01l.37.29a.08.08 0 0 1-.01.13 12.3 12.3 0 0 1-1.87.89.08.08 0 0 0-.04.11c.36.7.77 1.36 1.23 1.99a.08.08 0 0 0 .08.03 19.84 19.84 0 0 0 6-3.03.08.08 0 0 0 .03-.06c.5-5.18-.84-9.67-3.55-13.66a.06.06 0 0 0-.03-.03zM8.02 15.33c-1.18 0-2.16-1.09-2.16-2.42 0-1.33.96-2.42 2.16-2.42 1.21 0 2.18 1.1 2.16 2.42 0 1.33-.96 2.42-2.16 2.42zm7.97 0c-1.18 0-2.15-1.09-2.15-2.42 0-1.33.95-2.42 2.15-2.42 1.21 0 2.18 1.1 2.16 2.42 0 1.33-.95 2.42-2.16 2.42z"/></svg>`;
function avatar(row) {
    return `<svg class="avatar-icon" viewBox="0 0 24 24" role="img" aria-label="${escape(row.avatar)}"><path d="${avatars[row.avatar]}"/></svg>`;
}
function stats(title, row) {
    return `<section class="panel"><h2>${escape(title)}</h2><dl class="tiles">${Object.entries({ Wins: row.wins,
        Losses: row.losses, Draws: row.draws, Kills: row.kills, Deaths: row.deaths, Headshots: row.headshots,
        Hits: row.hits, 'Headshot rate': percent(row) }).map(([label, value]) =>
        `<div><dt>${label}</dt><dd>${value}</dd></div>`).join('')}</dl></section>`;
}
function card(profile, heading = 'h1') {
    return `<div class="player-card banner-${escape(profile.banner)}"><span class="avatar">${avatar(profile)}</span>
        <div class="player-id"><${heading}>${escape(profile.name)}</${heading}><span class="title">${escape(profile.title)}</span>
        <span class="badges">${profile.badges.map(b => `<span>${escape(b)}</span>`).join('')}</span></div></div>`;
}
function player(profile) {
    return `<div class="rise">${card(profile)}</div>
        <div class="split rise late">${stats(profile.period, profile.season)}${stats('Lifetime', profile.lifetime)}</div>`;
}
function standings({ period, previous, rows }, selected) {
    const tab = (key, label) => `<a href="standings${key ? '?period=' + encodeURIComponent(key) : ''}"${
        (selected ?? '') === key ? ' aria-current="page"' : ''}>${escape(label)}</a>`;
    const podium = rows.slice(0, 3).map((row, i) => `<a class="podium-card place-${i + 1} banner-${escape(row.banner ?? 'Slate')}"
        href="players/${row.id}"><span class="rank">${i + 1}</span><span class="avatar">${avatar(row)}</span>
        <strong>${escape(row.name)}</strong><span class="record"><b>${row.wins}</b> W <b>${row.losses}</b> L
        <b>${percent(row)}</b> HS</span></a>`).join('');
    return `<section class="page-hero"><img src="${images}/duel-prelude.jpg" alt="" width="1600" height="900">
        <div class="hero-row"><h1>Standings</h1><nav class="segmented" aria-label="Period">${tab('', 'Current season')}
        ${previous.map(key => tab(key, key)).join('')}${tab('lifetime', 'Lifetime')}</nav></div></section>
        ${rows.length ? `<div class="podium rise">${podium}</div>
        <section class="panel table-panel rise late"><table><caption>${escape(period)}</caption><thead><tr><th>Player</th>
        <th>Wins</th><th>Losses</th><th>Draws</th><th>Kills</th><th>Deaths</th><th>HS %</th></tr></thead>
        <tbody>${rows.map((row, i) => `<tr><td><a href="players/${row.id}"><span class="rank">${i + 1}</span>
        <span class="avatar small">${avatar(row)}</span>${escape(row.name)}</a></td><td class="win">${row.wins}</td>
        <td class="loss">${row.losses}</td><td>${row.draws}</td><td>${row.kills}</td><td>${row.deaths}</td>
        <td>${percent(row)}</td></tr>`).join('')}</tbody></table></section>`
        : `<section class="panel empty rise">${icon('trophy')}<h2>No completed scenes this period</h2></section>`}`;
}
const editor = `<section class="signin panel rise" id="login-card"><img class="mark" src="${images}/aimval-logo.svg" alt="" width="72" height="72">
    <h1>My profile</h1><button class="btn discord" id="login">${discord}<span>Sign in with Discord</span></button>
    <div id="pending" class="pending" hidden><a class="btn discord" target="_blank" rel="noopener noreferrer">${discord}<span>Open Discord again</span></a>
    <button class="btn ghost" id="cancel" type="button">Cancel</button></div></section>
    <section hidden id="editor" class="editor"><div class="head-row rise"><h1>My profile</h1><div class="actions">
    <a class="btn ghost" id="public">${icon('user')}<span>Public profile</span></a>
    <button class="btn ghost" id="logout" type="button">${icon('log-out')}<span>Sign out</span></button></div></div>
    <div class="editor-grid"><div class="preview rise" id="preview"></div>
    <form class="panel rise late"><fieldset class="picker"><legend>Avatar</legend><div class="options avatar-options" data-name="avatar"></div></fieldset>
    <fieldset class="picker"><legend>Banner</legend><div class="options banner-options" data-name="banner"></div></fieldset>
    <label class="field">Title<select name="title"></select></label>
    <fieldset class="picker"><legend>Badges</legend><div class="options badge-options" data-name="badges"></div></fieldset>
    <button class="btn">${icon('check')}<span>Update profile</span></button></form></div></section>
    <p role="alert"></p>`;
const agentToggle = agent => `<label class="agent"><input type="checkbox" name="allowedAgents" value="${agent}">
    <img src="${images}/agents/${agent}.webp" alt="" width="256" height="256" loading="lazy"><span>${agent[0].toUpperCase() + agent.slice(1)}</span></label>`;
const host = `<section class="signin panel rise" id="connect-card"><span class="tile">${icon('key')}</span><h1>Server manager</h1>
    <form id="connect" class="connect"><label class="field">Host key<input type="password" required autocomplete="off" id="key"></label>
    <button class="btn">${icon('link')}<span>Connect</span></button></form></section>
    <section id="controls" hidden><div class="head-row rise"><h1>Server manager</h1><output id="status" class="status"></output></div>
    <div class="toolbar rise"><button class="btn" data-action="start" type="button">${icon('play')}<span>Start</span></button>
    <button class="btn ghost" data-action="restart" type="button">${icon('refresh')}<span>Restart</span></button>
    <button class="btn ghost" data-action="stop" type="button">${icon('square')}<span>Stop</span></button>
    <button class="btn ghost push" id="disconnect" type="button">${icon('log-out')}<span>Disconnect</span></button></div>
    <form id="settings" class="settings rise late"><section class="panel"><h2>Match</h2><div class="fields">
    <label class="field wide">Name<input name="name" maxlength="80" required></label>
    <label class="field">Map<input name="map" required></label>
    <label class="field">Port<input name="port" type="number" min="1024" max="65535" required></label>
    <label class="field">Capacity<input name="capacity" type="number" min="2" max="64" required></label>
    <fieldset class="field"><legend>Visibility</legend><div class="segmented radios">
    <label><input type="radio" name="visibility" value="private">${icon('lock')}Private</label>
    <label><input type="radio" name="visibility" value="public">${icon('globe')}Public</label></div></fieldset></div>
    <div class="switches"><label class="switch"><input name="abilities" type="checkbox"><span></span>Abilities</label>
    <label class="switch"><input name="forceDefaultModel" type="checkbox"><span></span>Force default model</label></div></section>
    <section class="panel"><h2>Allowed agents</h2><div class="agents">${supportedAgents.map(agentToggle).join('')}</div></section>
    <button class="btn apply">${icon('check')}<span>Apply settings</span></button></form></section><p role="alert"></p>`;
const titles = { standings: 'Standings', me: 'My profile', host: 'Server manager', callback: 'Signed in' };

export async function website(request, response, accounts) {
    const url = new URL(request.url, 'http://localhost');
    const path = url.pathname.slice(prefix.length + 1);
    const headers = { 'Cache-Control': 'no-store', 'X-Content-Type-Options': 'nosniff',
        'Referrer-Policy': 'no-referrer', 'Content-Security-Policy':
            "default-src 'self'; frame-ancestors 'none'; base-uri 'none'; form-action 'self'" };
    if (assets.has(path)) {
        response.writeHead(200, { ...headers, 'Content-Type': path.endsWith('js')
            ? 'text/javascript' : 'text/css' }).end(assets.get(path));
        return true;
    }
    let page, title, status = 200;
    if (path === 'callback') {
        try {
            await accounts.callback(url.searchParams);
            page = `<section class="signin panel rise"><span class="tile ok">${icon('check')}</span><h1>Signed in</h1>
                <div class="actions"><a class="btn" href="${prefix}/me">${icon('user')}<span>My profile</span></a>
                <a class="btn ghost" href="${prefix}/standings">${icon('trophy')}<span>Standings</span></a></div></section>`;
            title = titles.callback;
        } catch (error) {
            // A browser lands here from Discord, so failures get a page instead of the JSON error body.
            if (!error.status) throw error;
            status = error.status;
            title = 'Sign-in failed';
            page = `<section class="signin panel rise"><span class="tile">${icon('lock')}</span><h1>${title}</h1>
                <p role="alert">${escape(error.message)}</p><a class="btn" href="${prefix}/me">${icon('refresh')}
                <span>Try again</span></a></section>`;
        }
    } else if (path === 'host') page = host;
    else if (path === 'me') page = accounts.discordAvailable ? editor :
        `<section class="signin panel rise"><img class="mark" src="${images}/aimval-logo.svg" alt="" width="72" height="72">
        <h1>My profile</h1><p role="alert">Discord sign-in is unavailable. You can play as a guest.</p></section>`;
    else if (path === 'standings' || !path) {
        const period = url.searchParams.get('period') ?? undefined;
        page = standings(accounts.account({ op: 'standings', period }), period);
        title = titles.standings;
    } else if (/^players\/[a-f0-9]{24}$/.test(path)) {
        const { profile } = accounts.account({ op: 'profile', id: path.slice(8) });
        page = player(profile);
        title = profile.name;
    } else return false;
    title ??= titles[path];
    const link = (href, label, name) => `<a href="${prefix}/${href}"${path === href || (!path && href === 'standings')
        ? ' aria-current="page"' : ''}>${icon(name)}<span>${label}</span></a>`;
    response.writeHead(status, { ...headers, 'Content-Type': 'text/html; charset=utf-8' }).end(`<!doctype html>
        <html lang="en"><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
        <title>${escape(title)} | AimVal Duels</title><link rel="icon" href="${images}/aimval-logo.svg" type="image/svg+xml">
        <meta name="theme-color" content="#0e151b"><link rel="stylesheet" href="${prefix}/site.css">
        <header class="topbar"><div class="wrap"><a class="brand" href="/aimval/" aria-label="AimVal home">
        <img class="brand-mark" src="${images}/aimval-logo.svg" alt="" width="34" height="34">
        <img class="brand-word" src="${images}/aimval-text-logo-white.svg" alt="AimVal" width="86" height="19"></a>
        <nav>${link('standings', 'Standings', 'trophy')}${link('me', 'My profile', 'user')}${link('host', 'Server manager', 'sliders')}</nav>
        </div></header><main class="wrap">${page}</main>
        <footer class="wrap">Built on openVaim. Maps, models and sounds belong to Riot Games. Independent from Riot Games.</footer>
        ${path === 'host' ? '<script src="site.js"></script>' : ''}
        ${path === 'me' && accounts.discordAvailable ? '<script src="profile.js"></script>' : ''}</html>`);
    return true;
}
