import { readFileSync } from 'node:fs';
import { supportedAgents } from './community.mjs';

const prefix = '/aimval/lobby';
const assets = new Map(['site.css', 'site.js', 'profile.js'].map(name =>
    [name, readFileSync(new URL(name, import.meta.url))]));
const escape = value => String(value).replaceAll('&', '&amp;').replaceAll('<', '&lt;')
    .replaceAll('>', '&gt;').replaceAll('"', '&quot;');
const percent = row => row.hits ? (100 * row.headshots / row.hits).toFixed(1) + '%' : 'N/A';
const avatars = { Compass: 'M12 2L20 20L12 16L4 20Z', Orbit: 'M12 2A10 10 0 1 0 12 22A10 10 0 1 0 12 2M1 19L23 5',
    Summit: 'M2 19L12 4L22 19ZM7 12L12 14L17 12', Bolt: 'M14 1L4 14H11L10 23L20 9H13Z' };
function avatar(row) {
    return `<svg viewBox="0 0 24 24" aria-label="${escape(row.avatar)}"><path d="${avatars[row.avatar]}"/></svg>`;
}
function stats(title, row) {
    return `<section><h2>${title}</h2><dl>${Object.entries({ Wins: row.wins, Losses: row.losses,
        Draws: row.draws, Kills: row.kills, Deaths: row.deaths, Headshots: row.headshots,
        Hits: row.hits, 'Headshot rate': percent(row) }).map(([label, value]) =>
        `<div><dt>${label}</dt><dd>${value}</dd></div>`).join('')}</dl></section>`;
}
function player(profile) {
    return `<div class="portrait ${escape(profile.banner)}">${avatar(profile)}
        <div><h1>${escape(profile.name)}</h1><strong>${escape(profile.title)}</strong>
        ${profile.badges.map(b => `<span>${escape(b)}</span>`).join('')}</div></div>
        <div class="split">${stats(profile.period, profile.season)}${stats('Lifetime', profile.lifetime)}</div>`;
}
function standings({ period, previous, rows }) {
    return `<div class="bar"><h1>Standings</h1><nav><a href="standings">Current season</a>
        ${previous.map(key => `<a href="standings?period=${key}">${key}</a>`).join('')}
        <a href="standings?period=lifetime">Lifetime</a></nav></div>
        <table><caption>${escape(period)}</caption><thead><tr><th>Player</th><th>Wins</th>
        <th>Losses</th><th>Draws</th><th>Kills</th><th>Deaths</th><th>HS %</th></tr></thead>
        <tbody>${rows.map((row, i) => `<tr><td><a href="players/${row.id}">${i + 1}
        ${avatar(row)} ${escape(row.name)}</a></td><td>${row.wins}</td><td>${row.losses}</td>
        <td>${row.draws}</td><td>${row.kills}</td><td>${row.deaths}</td><td>${percent(row)}</td></tr>`).join('')}
        </tbody></table>${rows.length ? '' : '<p>No completed scenes this period.</p>'}`;
}
const editor = `<h1>My profile</h1><button id="login">Sign in with Discord</button>
    <div id="pending" hidden><a target="_blank" rel="noopener noreferrer">Continue to Discord</a>
    <button id="cancel">Cancel</button></div>
    <section hidden id="editor"><div class="bar"><a id="public">View profile</a>
    <button id="logout">Sign out</button></div>
    <form><label>Avatar<select name="avatar"></select></label>
    <label>Banner<select name="banner"></select></label><label>Title<select name="title"></select></label>
    <fieldset><legend>Badges</legend></fieldset><button>Update profile</button></form></section>
    <p role="alert"></p>`;
const host = `<h1>Server manager</h1><form id="connect"><label>Host key
    <input type="password" required autocomplete="off" id="key"></label><button>Connect</button></form>
    <section id="controls" hidden><div class="bar"><output id="status"></output>
    <div><button data-action="start">Start</button> <button data-action="restart">Restart</button>
    <button data-action="stop">Stop</button> <button id="disconnect">Disconnect</button></div></div>
    <form id="settings"><label>Name<input name="name" maxlength="80" required></label>
    <label>Map<input name="map" required></label><label>Port<input name="port" type="number" min="1024" max="65535" required></label>
    <label>Capacity<input name="capacity" type="number" min="2" max="64" required></label>
    <label>Visibility<select name="visibility"><option>private</option><option>public</option></select></label>
    <label>Allowed agents<select name="allowedAgents" multiple size="6">
    ${supportedAgents.map(agent => `<option value="${agent}">${agent[0].toUpperCase() + agent.slice(1)}</option>`).join('')}</select></label>
    <label><input name="abilities" type="checkbox"> Abilities</label>
    <label><input name="forceDefaultModel" type="checkbox"> Force default model</label>
    <button>Apply settings</button></form></section><p role="alert"></p>`;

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
    let page;
    if (path === 'callback') {
        await accounts.callback(url.searchParams);
        page = '<h1>Signed in</h1><p>Return to AimVal.</p>';
    } else if (path === 'host') page = host;
    else if (path === 'me') page = accounts.discordAvailable ? editor :
        '<h1>My profile</h1><p role="alert">Discord sign-in is unavailable. You can play as a guest.</p>';
    else if (path === 'standings' || !path) page = standings(accounts.account({
        op: 'standings', period: url.searchParams.get('period') ?? undefined }));
    else if (/^players\/[a-f0-9]{24}$/.test(path)) page = player(accounts.account({
        op: 'profile', id: path.slice(8) }).profile);
    else return false;
    response.writeHead(200, { ...headers, 'Content-Type': 'text/html; charset=utf-8' }).end(`<!doctype html>
        <html lang="en"><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
        <title>AimVal Duels</title><link rel="stylesheet" href="${prefix}/site.css">
        <header><a href="${prefix}/standings">AimVal</a><nav><a href="${prefix}/standings">Standings</a>
        <a href="${prefix}/me">My profile</a><a href="${prefix}/host">Manage server</a></nav></header><main>${page}</main>
        ${path === 'host' ? '<script src="site.js"></script>' : ''}
        ${path === 'me' && accounts.discordAvailable ? '<script src="profile.js"></script>' : ''}</html>`);
    return true;
}
