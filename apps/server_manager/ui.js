const $ = id => document.getElementById(id);
const fields = $('editor').elements;
const token = location.hash.slice(1) || sessionStorage.token;
sessionStorage.token = token;
history.replaceState(null,'','/');
let last, busy = false;
function fill(settings) {
    for (const [key,value] of Object.entries(settings)) {
        const field = fields.namedItem(key);
        if (Array.isArray(value)) {
            for (const option of field.options) option.selected = value.includes(option.value);
        } else if (typeof value === 'boolean') field.checked = value;
        else field.value = value;
    }
}
function settings() {
    const form = new FormData($('editor'));
    return {name:form.get('name'),port:Number(form.get('port')),capacity:Number(form.get('capacity')),
        map:form.get('map'),visibility:form.get('visibility'),abilities:fields.abilities.checked,
        forceDefaultModel:fields.forceDefaultModel.checked,allowedAgents:form.getAll('allowedAgents')};
}
async function send(action, extra = {}) {
    if (busy && action === 'status') return;
    if (busy) return void ($('error').textContent = 'Wait for the current change to finish.');
    busy = true;
    try {
        const response = await fetch('/control',{method:'POST',headers:{Authorization:'Bearer ' + token},
            body:JSON.stringify({action,...extra})});
        if (response.status === 403) throw Error('Open the manager from start.bat.');
        const data = await response.json();
        if (!response.ok) throw Error(data.error);
        if (action !== 'status') $('error').textContent = '';
        $('terms').hidden = data.accepted;
        $('copy').textContent = data.terms;
        document.querySelector('main').hidden = !data.accepted;
        if (!last) {
            fields.map.replaceChildren(...data.catalog.maps.map(m => new Option(m,m)));
            fields.capacity.max = data.catalog.capacity;
            const agents = data.catalog.agents;
            fields.abilities.disabled = fields.allowedAgents.disabled = !agents.length;
            fields.allowedAgents.replaceChildren(...agents.map(a => new Option(a[0].toUpperCase() + a.slice(1),a)));
            if (!agents.length) fields.allowedAgents.add(new Option('Unavailable in this build'));
        }
        if (JSON.stringify(last?.settings) !== JSON.stringify(data.settings)) fill(data.settings);
        $('names').replaceChildren(...Object.keys(data.presets).map(name => new Option(name,name)));
        $('state').textContent = data.running ? 'Running · ' + (data.count ?? '?') + ' players' : 'Stopped';
        $('management').checked = data.management;
        $('start').disabled = data.running;
        $('stop').disabled = $('restart').disabled = !data.running;
        $('network').textContent = data.message || (data.code ? 'Public · ' + data.code :
            data.settings.visibility === 'private' ? 'Private' : 'Forward UDP port ' + data.settings.port);
        const text = data.console.join('\n');
        if ($('log').textContent !== text) {
            $('log').textContent = text;
            $('log').scrollTop = $('log').scrollHeight;
        }
        last = data;
    } catch (e) { $('error').textContent = e.message; }
    finally { busy = false; }
}
$('agree').onchange = () => $('accept').disabled = !$('agree').checked;
$('accept').onclick = () => send('accept',{confirmed:$('agree').checked});
$('management').onchange = e => send('management',{management:e.target.checked});
$('editor').onsubmit = e => {
    e.preventDefault();
    if (confirm('Apply these settings? A running server will restart.'))
        send('configure',{settings:settings(),confirmed:true});
};
$('save').onclick = () => send('preset',{settings:settings(),preset:$('preset').value});
$('load').onclick = () => {
    const name = $('preset').value;
    if (Object.hasOwn(last.presets,name)) fill(last.presets[name]);
    else $('error').textContent = 'Choose a saved preset.';
};
for (const action of ['start','stop','restart']) $(action).onclick = () => {
    if (action !== 'stop' && Object.entries(settings()).some(([key,value]) =>
        key === 'allowedAgents' ? value.length !== last.settings[key].length ||
            value.some(agent => !last.settings[key].includes(agent)) : value !== last.settings[key])) {
        $('error').textContent = 'Apply your settings first.';
        return;
    }
    if (action === 'start' || confirm('Disconnect players and ' + action + '?')) send(action,{confirmed:true});
};
send('status');
setInterval(() => send('status'),2000);
