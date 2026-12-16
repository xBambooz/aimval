'use strict';
const find = selector => document.querySelector(selector);
const form = find('form');
const warning = find('[role=alert]');
const preview = find('#preview');
const avatars = { Compass: 'M12 2L20 20L12 16L4 20Z', Orbit: 'M12 2A10 10 0 1 0 12 22A10 10 0 1 0 12 2M1 19L23 5',
    Summit: 'M2 19L12 4L22 19ZM7 12L12 14L17 12', Bolt: 'M14 1L4 14H11L10 23L20 9H13Z' };
let key, timer, current, token = sessionStorage.getItem('aimval-account');

function show(selector) {
    find('#login-card').hidden = selector === '#editor';
    find('#login').hidden = selector !== '#login';
    find('#pending').hidden = selector !== '#pending';
    find('#editor').hidden = selector !== '#editor';
}
async function account(op, fields = {}) {
    const response = await fetch('account', {
        method: 'POST', headers: { 'Content-Type': 'application/json',
            ...(token && { Authorization: 'Bearer ' + token }) },
        body: JSON.stringify({ ...fields, op })
    });
    const result = await response.json();
    if (!response.ok) throw Error(result.error);
    return result;
}
function element(tag, className, text) {
    const node = document.createElement(tag);
    if (className) node.className = className;
    if (text !== undefined) node.textContent = text;
    return node;
}
function avatarIcon(name) {
    const svg = document.createElementNS('http://www.w3.org/2000/svg', 'svg');
    svg.setAttribute('viewBox', '0 0 24 24');
    svg.setAttribute('class', 'avatar-icon');
    svg.setAttribute('aria-hidden', 'true');
    const path = document.createElementNS('http://www.w3.org/2000/svg', 'path');
    path.setAttribute('d', avatars[name] ?? avatars.Compass);
    svg.append(path);
    return svg;
}
function choice(name, value, type, checked, content) {
    const label = element('label', 'option');
    const input = document.createElement('input');
    input.type = type;
    input.name = name;
    input.value = value;
    input.checked = checked;
    label.append(input, ...content);
    return label;
}
function renderPreview() {
    if (!current) return;
    const fields = new FormData(form);
    const banner = fields.get('banner') ?? current.banner;
    const card = element('div', 'player-card banner-' + banner);
    const avatar = element('span', 'avatar');
    avatar.append(avatarIcon(fields.get('avatar') ?? current.avatar));
    const id = element('div', 'player-id');
    const badges = element('span', 'badges');
    for (const badge of fields.getAll('badges')) badges.append(element('span', '', badge));
    id.append(element('h2', '', current.name), element('span', 'title', fields.get('title') ?? current.title), badges);
    card.append(avatar, id);
    preview.replaceChildren(card);
}
function edit({ profile, options }) {
    current = profile;
    show('#editor');
    find('#public').href = 'players/' + profile.id;
    find('.avatar-options').replaceChildren(...options.avatars.map(value => choice('avatar', value, 'radio',
        value === profile.avatar, [avatarIcon(value), element('span', '', value)])));
    find('.banner-options').replaceChildren(...options.banners.map(value => choice('banner', value, 'radio',
        value === profile.banner, [element('span', 'swatch banner-' + value), element('span', '', value)])));
    find('.badge-options').replaceChildren(...options.badges.map(value => choice('badges', value, 'checkbox',
        profile.badges.includes(value), [element('span', '', value)])));
    const title = form.elements.namedItem('title');
    title.replaceChildren(...options.titles.map(value => new Option(value, value)));
    title.value = profile.title;
    renderPreview();
}
function reset(error) {
    clearTimeout(timer);
    key = token = current = null;
    sessionStorage.removeItem('aimval-account');
    show('#login');
    warning.textContent = error?.message ?? '';
}
async function poll(pending) {
    try {
        const data = await account('poll', { key: pending });
        if (pending !== key) return;
        if (data.pending) timer = setTimeout(() => poll(pending), 3000);
        else {
            token = data.token;
            sessionStorage.setItem('aimval-account', token);
            edit(data);
        }
    } catch (error) { if (pending === key) reset(error); }
}
find('#login').onclick = async () => {
    warning.textContent = '';
    find('#login').disabled = true;
    // Open the tab inside the click so it is not blocked, then send it to Discord.
    const tab = window.open('', '_blank');
    try {
        const login = await account('login');
        key = login.key;
        find('#pending a').href = login.url;
        if (tab) { tab.opener = null; tab.location.href = login.url; }
        show('#pending');
        poll(key);
    } catch (error) { tab?.close(); reset(error); }
    finally { find('#login').disabled = false; }
};
find('#cancel').onclick = () => {
    account('cancel', { key }).catch(() => {});
    reset();
};
find('#logout').onclick = async () => {
    try { await account('logout'); reset(); }
    catch (error) { reset(error); }
};
form.oninput = renderPreview;
form.onsubmit = async event => {
    event.preventDefault();
    warning.textContent = '';
    const fields = new FormData(form);
    try {
        const result = await account('update', { ...Object.fromEntries(fields), badges: fields.getAll('badges') });
        location.assign('players/' + result.profile.id);
    } catch (error) { warning.textContent = error.message; }
};
if (token) account('me').then(edit).catch(reset);
