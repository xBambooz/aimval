// Everything is relative to /browse so the same page works behind the
// deployment's /aimval/workshop/ prefix and on a local test server.
const escape = value => String(value).replaceAll('&', '&amp;').replaceAll('<', '&lt;')
    .replaceAll('>', '&gt;').replaceAll('"', '&quot;').replaceAll("'", '&#39;');
const link = params => '?' + escape(new URLSearchParams(params));
const mapLabel = (id, names) => !id ? 'Range' : Object.hasOwn(names, id) ? names[id] : id;

function page(response, title, body, status = 200) {
    response.writeHead(status, {
        'Content-Type': 'text/html; charset=utf-8',
        'Cache-Control': 'no-store',
        'X-Content-Type-Options': 'nosniff',
        'Referrer-Policy': 'no-referrer',
        'Content-Security-Policy': "default-src 'none'; style-src 'unsafe-inline'; form-action 'self'; base-uri 'none'; frame-ancestors 'none'"
    }).end(`<!doctype html>
<html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width, initial-scale=1">
<title>${escape(title)} · AimVal Workshop</title>
<style>
*{box-sizing:border-box}body{margin:0;background:#0d1620;color:#f2f5f8;font:1rem/1.55 system-ui,sans-serif;color-scheme:dark}
main{max-width:62rem;margin:auto;padding:clamp(1.2rem,5vw,4rem);overflow-wrap:anywhere}
header{border-left:4px solid #ff6571;padding-left:.8rem;text-transform:uppercase;font-size:.84rem;letter-spacing:.14em;font-weight:750}
h1{font-size:clamp(2rem,6vw,3.5rem);line-height:1.1;letter-spacing:-.035em;margin:.65em 0}
a{color:#f2f5f8;text-underline-offset:.22em}a:hover{color:#ff959c}
a:focus-visible,button:focus-visible,input:focus-visible,select:focus-visible{outline:3px solid #75e2d2;outline-offset:3px}
form,nav,.row{display:flex;flex-wrap:wrap;gap:1rem;align-items:end}
label,small,code,p{color:#bdcbd9}label,small{font-size:.9rem}label{flex:1 1 8rem}label:first-child{flex:3 1 15rem}
input,select,button,.download{font:inherit;border:1px solid #465769;background:#162637;padding:.7rem .9rem;border-radius:.25rem}
input,select{display:block;width:100%;font-size:1rem;margin-top:.35rem;height:3.1rem}
button,.download{background:#ff747f;color:#101b28;font-weight:750;cursor:pointer;text-decoration:none;border:0;display:inline-block}
button:hover,.download:hover{background:#ff939c;color:#101b28}
ul{list-style:none;margin:0;padding:0}nav,.row{align-items:center;justify-content:space-between}
.row{padding:1rem 0;border-top:1px solid #304051;gap:.65rem;text-decoration:none}
.row strong{display:block;font-size:1.15rem}.row span{min-width:0}nav{padding:1.25rem 0;border-top:1px solid #304051}
article p{white-space:pre-wrap;max-width:65ch}article{margin-bottom:2rem}
</style></head><body><main><header><a href="browse">AimVal Workshop</a></header>${body}</main></body></html>`);
}

export function browseCatalog(response, results, filters, maps, names) {
    const { q, map, sort } = filters;
    const { items, total, page: current, pageSize } = results;
    const pages = Math.max(1, Math.ceil(total / pageSize));
    const options = [...maps].sort((a, b) => mapLabel(a, names).localeCompare(mapLabel(b, names)))
        .map(id => `<option value="${escape(id)}"${map === id ? ' selected' : ''}>${escape(mapLabel(id, names))}</option>`);
    const rows = items.map(item => `<li><a class="row" href="${link({ ...filters, drill: item.shareCode })}">
        <span><strong>${escape(item.title)}</strong><small>${escape(mapLabel(item.mapId, names))} · ${escape(item.shareCode)}</small></span>
        <span>${item.likes} ${item.likes === 1 ? 'like' : 'likes'} &nbsp; →</span></a></li>`);
    const previous = current > 1 ? `<a rel="prev" href="${link({ ...filters, page: Math.min(pages, current - 1) })}">Previous</a>` : '';
    const next = current < pages ? `<a rel="next" href="${link({ ...filters, page: current + 1 })}">Next</a>` : '';
    page(response, 'Drills', `<h1>Community drills</h1>
        <form method="get">
        ${filters.ranked ? '<input type="hidden" name="ranked" value="1">' : ''}
        <label>Title, creator or code<input type="search" name="q" maxlength="128" value="${escape(q)}"></label>
        <label>Map<select name="map"><option value="">All maps</option>${options.join('')}</select></label>
        <label>Sort<select name="sort"><option value="newest">Newest</option>
        <option value="popular"${sort === 'popular' ? ' selected' : ''}>Most liked</option>
        <option value="weekly"${sort === 'weekly' ? ' selected' : ''}>Most liked this week</option></select></label>
        <button type="submit">Search</button></form>
        <p>${total} ${total === 1 ? 'drill' : 'drills'} · <a href="browse">Clear filters</a></p>
        ${rows.length ? '<ul>' + rows.join('') + '</ul>' : '<p>No drills on this page.</p>'}
        <nav aria-label="Pages">${previous}${current <= pages ? 'Page ' + current + ' of ' + pages : ''}${next}</nav>`);
}

export function browseDrill(response, row, file, filters, names) {
    if (!row) return page(response, 'Unavailable', '<h1>Drill unavailable</h1><a href="browse">Browse drills</a>', 404);
    const download = file ? `<a class="download" href="v1/scenes/${encodeURIComponent(row.share_code)}?format=drill">Download JSON</a>
        <p>In AimVal, open Creator, choose <strong>Import drill</strong> and select the downloaded file.
        Use 3D preview to check it before saving.</p>`
        : '<p>Preview only. This upload lacks the fields Creator needs for import.</p>';
    page(response, row.title, `<article><h1>${escape(row.title)}</h1>
        <p>${escape(mapLabel(row.map_id, names))} · by ${escape(row.author)} · <code>${escape(row.share_code)}</code></p>
        <p>${escape(row.description)}</p>${download}</article><a href="${link(filters)}">← Back to drills</a>`);
}
