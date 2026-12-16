'use strict';
const find = selector => document.querySelector(selector);
const form = find('#settings');
const alertText = find('[role=alert]');
let credential, timer;

async function manage(action, settings) {
    if (action && !confirm('Confirm ' + action + '? This can interrupt active games.')) return;
    const key = credential;
    try {
        const response = await fetch('manage', { method: 'POST', headers: {
            'Content-Type': 'application/json', Authorization: 'Bearer ' + key },
            body: JSON.stringify(action ? { op: 'command', action, settings, confirm: true } : { op: 'status' }) });
        const data = await response.json();
        if (key !== credential) return;
        if (!response.ok) throw Error(data.error);
        const first = find('#controls').hidden;
        find('#connect-card').hidden = true;
        find('#controls').hidden = false;
        find('#status').dataset.state = !data.online ? 'offline' : data.pending ? 'pending' : data.running ? 'running' : 'stopped';
        find('#status').textContent = !data.online ? 'Manager offline' : data.pending ?
            'Waiting for ' + data.pending : data.running ? 'Running ' + (data.room ?
                data.room.code + ' · ' + data.room.count + '/' + data.room.capacity : 'privately') : 'Stopped';
        alertText.textContent = data.result?.error || '';
        if (first || !form.dataset.dirty && !data.pending) {
            for (const [name, value] of Object.entries(data.settings || {})) {
                const field = form.elements.namedItem(name);
                if (!field) continue;
                if (Array.isArray(value)) {
                    for (const input of form.querySelectorAll('[name="' + name + '"]')) input.checked = value.includes(input.value);
                } else if (field.type === 'checkbox') field.checked = value;
                else field.value = value;
            }
        }
        if (action === 'configure') delete form.dataset.dirty;
        if (!timer) timer = setInterval(() => manage(), 4000);
    } catch (error) { alertText.textContent = error.message; }
}
find('#connect').onsubmit = event => {
    event.preventDefault();
    credential = find('#key').value.trim();
    find('#key').value = '';
    manage();
};
find('#disconnect').onclick = () => location.reload();
for (const button of document.querySelectorAll('[data-action]')) {
    button.onclick = () => manage(button.dataset.action);
}
form.oninput = () => { form.dataset.dirty = 'yes'; };
form.onsubmit = event => {
    event.preventDefault();
    const fields = new FormData(form);
    const settings = Object.fromEntries(fields);
    settings.port = Number(settings.port);
    settings.capacity = Number(settings.capacity);
    settings.allowedAgents = fields.getAll('allowedAgents');
    settings.abilities = Boolean(settings.abilities);
    settings.forceDefaultModel = Boolean(settings.forceDefaultModel);
    manage('configure', settings);
};
