'use strict';
const find = selector => document.querySelector(selector);
const form = find('form');
const warning = find('[role=alert]');
let key, timer, token = sessionStorage.getItem('aimval-account');

function show(selector) {
    for (const item of ['#login', '#pending', '#editor']) find(item).hidden = item !== selector;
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
function edit({ profile, options }) {
    show('#editor');
    find('#public').href = 'players/' + profile.id;
    find('#public').textContent = 'View ' + profile.name + ' on AimVal';
    for (const name of ['avatar', 'title', 'banner']) {
        const select = form.elements.namedItem(name);
        select.replaceChildren(...options[name + 's'].map(value => new Option(value, value)));
        select.value = profile[name];
    }
    for (const label of form.querySelectorAll('fieldset label')) label.remove();
    for (const badge of options.badges) {
        const label = document.createElement('label');
        const input = document.createElement('input');
        input.type = 'checkbox';
        input.name = 'badges';
        input.value = badge;
        input.checked = profile.badges.includes(badge);
        label.append(input, badge);
        find('fieldset').append(label);
    }
}
function reset(error) {
    clearTimeout(timer);
    key = token = null;
    sessionStorage.removeItem('aimval-account');
    show('#login');
    warning.textContent = error?.message ?? '';
}
async function poll(current) {
    try {
        const data = await account('poll', { key: current });
        if (current !== key) return;
        if (data.pending) timer = setTimeout(() => poll(current), 3000);
        else {
            token = data.token;
            sessionStorage.setItem('aimval-account', token);
            edit(data);
        }
    } catch (error) { if (current === key) reset(error); }
}
find('#login').onclick = async () => {
    warning.textContent = '';
    find('#login').disabled = true;
    try {
        const login = await account('login');
        key = login.key;
        find('#pending a').href = login.url;
        show('#pending');
        poll(key);
    } catch (error) { reset(error); }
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
