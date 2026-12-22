// The flight log page (log.html): a search of the extras service's flight log
// (extras/flightlog.py) through extras/log. The search is the page's address, so a
// search can be bookmarked or linked to, and everything in the results that can be
// searched for is a link: log.html?view=moves&ap=KDFW&rwy=17C&when=yesterday
//   view  flights (heard here, the default) or moves (arrivals, departures, go-arounds)
//   when  today, yesterday, a number of days, month, all, or dates with from and to (yyyy-mm-dd)
'use strict';

const $ = (s) => document.querySelector(s);
const esc = (s) => String(s == null ? '' : s).replace(/[&<>"]/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;' }[c]));
const pad = (n) => (n < 10 ? '0' : '') + n;
const FIELDS = ['view', 'cs', 'type', 'ac', 'ap', 'rwy', 'kind', 'why', 'when', 'from', 'to'];
const HOT = ['emergency', 'diverting', 'go-around'];

// an airline's name typed as the callsign: its code ("Delta", "american")
function airlineCode(s) {
    const t = s.trim().toLowerCase();
    if (t.length < 3 || /\d/.test(t)) return s.trim();
    if (AIRLINES[t.toUpperCase()]) return t.toUpperCase();
    const e = Object.entries(AIRLINES), hit = e.find(([, v]) => v[0].toLowerCase() === t) || (t.length > 3 && e.find(([, v]) => v[0].toLowerCase().startsWith(t)));
    return hit ? hit[0] : s.trim();
}

// the Unix times a period means: [from, to), 0 where it is open. Days are the page's: local, or UTC
function period(when, from, to, now, utc) {
    const day = (y, m, d) => (utc ? Date.UTC(y, m, d) : new Date(y, m, d).getTime()) / 1000;
    const n = new Date(now * 1000), Y = utc ? n.getUTCFullYear() : n.getFullYear(), M = utc ? n.getUTCMonth() : n.getMonth(), D = utc ? n.getUTCDate() : n.getDate();
    const ymd = (s, more) => { const m = /^(\d{4})-(\d\d)-(\d\d)$/.exec(s || ''); return m ? day(+m[1], m[2] - 1, +m[3] + more) : 0; };
    if (when === 'today') return [day(Y, M, D), 0];
    if (when === 'yesterday') return [day(Y, M, D - 1), day(Y, M, D)];
    if (when === 'month') return [day(Y, M, 1), 0];
    if (when === 'all') return [0, 0];
    if (when === 'dates') return [ymd(from, 0), ymd(to, 1)];
    return [day(Y, M, D - (Math.min(3660, parseInt(when, 10) || 7) - 1)), 0];
}

// a link to a search: the one shown, with these changes
function linkTo(q, change) {
    const p = new URLSearchParams();
    for (const [k, v] of Object.entries({ ...q, ...change })) if (v && !(k === 'view' && v === 'flights')) p.set(k, v);
    return 'log.html' + (p.toString() ? '?' + p : '');
}

function readQuery(search) {
    const p = new URLSearchParams(search), q = {};
    for (const k of FIELDS) q[k] = (p.get(k) || '').trim();
    q.view = q.view === 'moves' ? 'moves' : 'flights';
    if (!q.when) q.when = q.from || q.to ? 'dates' : '7';
    if (q.when !== 'dates') q.from = q.to = '';
    if (q.view === 'moves') q.ac = q.why = ''; else q.rwy = q.kind = '';
    return q;
}

function apiUrl(q, now, utc, offset) {
    const p = new URLSearchParams({ view: q.view }), [a, b] = period(q.when, q.from, q.to, now, utc);
    for (const k of ['type', 'ac', 'ap', 'rwy', 'kind', 'why']) if (q[k]) p.set(k, q[k]);
    if (q.cs) p.set('cs', airlineCode(q.cs));
    if (a) p.set('from', a);
    if (b) p.set('to', b);
    if (offset) p.set('offset', offset); else { p.set('stats', '1'); p.set('tz', utc ? 0 : new Date(now * 1000).getTimezoneOffset()); }
    return 'extras/log?' + p;
}

let q, utc = false, types = {}, got = 0, lastDay = '', started = 0;

const dt = (t) => { const d = new Date(t * 1000); return utc ? [d.getUTCFullYear(), d.getUTCMonth(), d.getUTCDate(), d.getUTCHours(), d.getUTCMinutes()] : [d.getFullYear(), d.getMonth(), d.getDate(), d.getHours(), d.getMinutes()]; };
const hhmm = (t) => { const d = dt(t); return `${pad(d[3])}:${pad(d[4])}`; };
const MONTHS = ['Jan', 'Feb', 'Mar', 'Apr', 'May', 'Jun', 'Jul', 'Aug', 'Sep', 'Oct', 'Nov', 'Dec'];
const dayName = (t) => { const d = dt(t); return `${d[2]} ${MONTHS[d[1]]} ${d[0]}`; };
const link = (text, change, title) => (text ? `<a href="${esc(linkTo(q, change))}"${title ? ` title="${esc(title)}"` : ''}>${esc(text)}</a>` : '');
const dur = (s) => (s < 90 ? '1 min' : s < 3600 ? `${Math.round(s / 60)} min` : `${Math.floor(s / 3600)} h ${pad(Math.floor(s % 3600 / 60))} min`);
const alt = (a) => (a == null ? '' : a >= 18000 ? `FL${Math.round(a / 100)}` : a <= 0 ? 'ground' : `${(Math.round(a / 100) * 100).toLocaleString('en-US')} ft`);

function flightCell(r) {
    const al = airline(r.cs);
    return `<td>${al ? `<a class="al" style="background:${al.col};color:#000" href="${esc(linkTo(q, { cs: al.code }))}" title="${esc(al.name)}">${al.code}</a>` : ''}<span class="fl">${r.cs ? link(r.cs, { cs: r.cs }) : '<span class="muted">no callsign</span>'}</span></td>`;
}
function typeCell(r) {
    return `<td class="ac">${link(r.type, { type: r.type }, types[r.type])}<span class="two">${esc(types[r.type] || '')}</span></td>`;
}
// the aircraft: its registration, or its address; both lead to its flights
function regCell(r) {
    const all = { view: 'flights', cs: '', type: '', ap: '', rwy: '', kind: '', why: '', ac: r.hex, when: 'all', from: '', to: '' };
    return `<td class="ac hide-s">${r.hex ? link(r.reg || r.hex, all, 'All flights of this aircraft') : ''}${r.reg && r.hex ? `<span class="two">${esc(r.hex)}</span>` : ''}</td>`;
}
const apLink = (code) => link(code, { ap: code }) || '<span class="muted">?</span>';
const rwyLink = (ap, rwy) => (rwy ? link(rwy, { view: 'moves', ap, rwy }) : '');

function flightRow(r) {
    const why = r.why ? r.why.split(',') : [];
    const t = (at, rwy, ap, what) => (at ? `${what} ${hhmm(at)}${rwy ? ` runway ${rwyLink(ap, rwy)}` : ''}` : '');
    const times = [t(r.off, r.offrwy, r.dep, 'off'), t(r.on, r.onrwy, r.arr, 'landed')].filter(Boolean).join(' · ');
    return `<td class="t">${hhmm(r.t0)}<small>${dur(r.t1 - r.t0)}</small></td>${flightCell(r)}${regCell(r)}${typeCell(r)}`
        + `<td class="ap"><b>${r.dep || r.arr ? `${apLink(r.dep)} &rarr; ${apLink(r.arr)}` : ''}</b><span class="two" style="max-width:320px">${times}</span></td>`
        + `<td class="ac hide-s">${alt(r.hi)}<span class="two">${r.gs ? `${r.gs} kt` : ''}</span></td><td class="ac hide-s">${r.nm == null ? '' : `${r.nm} nm`}</td>`
        + `<td class="notes">${why.map((w) => `<span class="why${HOT.includes(w) ? ' hot' : ''}">${esc(w === 'emergency' ? `squawk ${r.sq}` : w)}</span>`).join('')}</td>`;
}
const KIND = { A: ['Landed', 'ok'], D: ['Took off', 'air'], G: ['Went around', 'ga'] };
function moveRow(r) {
    const k = KIND[r.kind] || [r.kind, 'done'];
    return `<td class="t"><a href="board.html?airport=${encodeURIComponent(r.ap)}&amp;t=${r.t - 60}" title="The airport's board a minute before">${hhmm(r.t)}</a></td><td><span class="pill ${k[1]}" style="animation:none">${esc(k[0])}</span></td><td class="ap"><b>${apLink(r.ap)}</b></td><td class="ac">${rwyLink(r.ap, r.rwy)}</td>`
        + `${flightCell(r)}<td class="ap"><b>${r.other ? `<span class="muted">${r.kind === 'A' ? 'from' : 'to'}</span> ${link(r.other, { ap: r.other })}` : ''}</b></td>${regCell(r)}${typeCell(r)}`;
}
const HEAD = {
    flights: '<th class="t">Heard</th><th>Flight</th><th class="hide-s">Aircraft</th><th>Type</th><th>Route</th><th class="hide-s">Highest</th><th class="hide-s">Nearest</th><th>Notable</th>',
    moves: '<th class="t">Time</th><th></th><th>Airport</th><th>Runway</th><th>Flight</th><th>From / to</th><th class="hide-s">Aircraft</th><th>Type</th>',
};

function addRows(j) {
    Object.assign(types, j.types);
    const out = [], moves = q.view === 'moves', span = 8;
    for (const row of j.rows) {
        const r = {}; j.cols.forEach((c, i) => { r[c] = row[i]; });
        const day = dayName(moves ? r.t : r.t0);
        if (day !== lastDay) { out.push(`<tr><th colspan="${span}">${day}</th></tr>`); lastDay = day; }
        out.push(`<tr>${moves ? moveRow(r) : flightRow(r)}</tr>`);
    }
    $('#rows').insertAdjacentHTML('beforeend', out.join(''));
    got += j.rows.length;
}

// a bar for each day; every day between the first and last is there, also the empty ones
function dayChart(days) {
    if (days.length < 2) return '';
    const n = new Map(days), a = days[0][0], b = days[days.length - 1][0], w = 600 / (b - a + 1), top = Math.max(...n.values()), bars = [];
    const iso = (d) => new Date(d * 86400000).toISOString().slice(0, 10);
    for (let d = a; d <= b; d++) {
        const c = n.get(d) || 0, h = c / top * 125, date = iso(d);
        bars.push(`<a href="${esc(linkTo(q, { when: 'dates', from: date, to: date }))}"><title>${date}: ${c.toLocaleString('en-US')}</title><rect x="${((d - a) * w).toFixed(2)}" y="0" width="${w.toFixed(2)}" height="150" fill="transparent"/>`
            + `<rect x="${((d - a) * w + Math.min(1, w * 0.1)).toFixed(2)}" y="${(130 - h).toFixed(1)}" width="${(w - Math.min(2, w * 0.2)).toFixed(2)}" height="${h.toFixed(1)}" fill="#4ea4ff"/></a>`);
    }
    return `<div class="card"><h3>By day <span class="muted">most: ${top.toLocaleString('en-US')}</span></h3><svg viewBox="0 0 600 132" preserveAspectRatio="none" aria-label="Count for each day">${bars.join('')}</svg>`
        + `<div style="display:flex;justify-content:space-between"><small>${iso(a)}</small><small>${iso(b)}</small></div></div>`;
}
function topCard(title, list, change, label) {
    if (!list || list.length < 2) return '';
    return `<div class="card"><h3>${title}</h3><div class="top">${list.slice(0, 8).map(([k, n]) => `${link(label ? label(k) : k, change(k)) || '<a></a>'}<span>${n.toLocaleString('en-US')}</span>`).join('')}</div></div>`;
}

function showAnswer(j) {
    const total = j.total == null ? '' : j.total, what = q.view === 'moves' ? 'movement' : 'flight';
    let m = total === '' ? `The newest ${what}s; there are too many to count quickly, so try fewer days.` : `<b>${total.toLocaleString('en-US')}</b> ${what}${total === 1 ? '' : 's'}`;
    if (!j.rows.length) m = j.since ? `No ${what}s match. Try more days or fewer fields.` : q.view === 'moves' ? 'No movements yet. Arrivals and departures come from FAA SWIM (extras service).' : 'The log is empty: flights appear here a minute after they are heard.';
    if (j.since) m += ` <span class="muted">· the log begins ${dayName(j.since)} and keeps ${j.days} days</span>`;
    $('#msg').innerHTML = m;
    const s = j.stats;
    $('#stats').innerHTML = s && j.rows.length ? dayChart(s.day)
        + topCard('Airports', s.airport, (k) => ({ ap: k })) + topCard('Runways', s.runway, (k) => ({ ap: k.split(' ')[0], rwy: k.split(' ')[1] }))
        + topCard('Airlines', s.airline, (k) => ({ cs: k }), (k) => (AIRLINES[k] ? `${AIRLINES[k][0]} (${k})` : k))
        + topCard('Types', s.type, (k) => ({ type: k }), (k) => (types[k] ? `${k}  ${types[k]}` : k))
        + topCard('Routes', s.route, (k) => ({ ap: k.split(' - ')[0] })) : '';
}

async function load(more) {
    $('#more').disabled = true;
    try {
        const r = await fetch(apiUrl(q, started, utc, more ? got : 0), { cache: 'no-store' });
        const j = await r.json().catch(() => null);
        if (!r.ok || !j) throw new Error((j && j.error) || (r.status === 404 ? 'The flight log is not available: it needs the wasm1090-extras service (extras/README.md).' : `The flight log did not answer (${r.status}).`));
        if (!more) { got = 0; lastDay = ''; $('#rows').innerHTML = ''; $('#head').innerHTML = `<tr>${HEAD[q.view]}</tr>`; }
        addRows(j);
        if (!more) showAnswer(j);
        $('#list').hidden = !got;
        $('#more').hidden = j.rows.length < 100;
    } catch (e) {
        $('#msg').textContent = e.message;
        if (!more) { $('#list').hidden = true; $('#stats').innerHTML = ''; }
    }
    $('#more').disabled = false;
}

function start() {
    try { utc = localStorage.getItem('wasm1090-board-utc') === '1'; } catch (e) { /* private mode */ }
    q = readQuery(location.search);
    started = Math.floor(Date.now() / 1000);
    const f = $('#find');
    for (const k of FIELDS) {
        const el = f.elements[k];
        if (k === 'when' && ![...el.options].some((o) => o.value === q.when)) el.add(new Option(`Last ${parseInt(q.when, 10) || 7} days`, q.when));
        el.value = q[k];
    }
    const dates = () => { for (const el of f.querySelectorAll('.d')) el.hidden = f.elements.when.value !== 'dates'; };
    for (const el of f.querySelectorAll(q.view === 'moves' ? '.f' : '.m')) el.hidden = true;
    f.elements.when.onchange = dates; dates();
    f.onsubmit = (e) => { e.preventDefault(); const n = {}; for (const k of FIELDS) n[k] = f.elements[k].value.trim(); if (n.when !== 'dates') n.from = n.to = ''; location.href = linkTo(n, {}); };
    $('#clear').href = linkTo({ view: q.view }, {});
    $('#tabs').innerHTML = [['flights', 'Flights heard here'], ['moves', 'Arrivals and departures']].map(([v, name]) => `<a href="${esc(linkTo(q, { view: v }))}"${v === q.view ? ' class="on" aria-current="page"' : ''}>${name}</a>`).join('');
    const tz = $('#tzbtn');
    tz.textContent = utc ? 'UTC' : 'Local';
    tz.onclick = () => { utc = !utc; try { localStorage.setItem('wasm1090-board-utc', utc ? '1' : '0'); } catch (e) { /* private mode */ } tz.textContent = utc ? 'UTC' : 'Local'; load(false); };
    $('#more').onclick = () => load(true);
    load(false);
}
if (typeof document !== 'undefined') start();
