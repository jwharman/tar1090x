// Airport board (board.html): departures and arrivals at one airport, its ATIS,
// runways in use, FAA status, the aircraft on final and on the ground, and a
// surface map.
//
// The surface map is the WebAssembly plotter (plotter.wasm) run with embed=1:
// the map only. The same module also works out the arrivals, departures and
// go-arounds from the positions it sees, the aircraft lined up on final, and
// what the aircraft database says about each aircraft; board_json() hands that
// over (wasm/plotter/boardpage.h). The FAA's flight plans, reported movements,
// tower clearances and ATIS come from the extras service's flights.json, which
// the module fetches anyway: this page reads the same download. FAA delays
// come from extras/faa.json. Without the extras service the boards show what
// this receiver saw.
//
// board.html?airport=KDFW&t=<Unix time> is the same page at an earlier time (the
// replay, further down): the movements, ATIS, runways and delays from the flight
// log, and the aircraft from tar1090's history chunks for as far as they go back.
'use strict';

const $ = (s) => document.querySelector(s);
const esc = (s) => String(s == null ? '' : s).replace(/[&<>"]/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;' }[c]));

const st = {
    id: '', B: null, FL: null, FAA: null, names: {}, asked: new Set(), sel: '', utc: false,
    viewSet: '', lastDep: '', lastArr: '', X: null, rep: null,
};
try { st.utc = localStorage.getItem('wasm1090-board-utc') === '1'; } catch (e) { /* private mode */ }

// ---- helpers ---------------------------------------------------------------------------
// the tower clearance's gate: "G" then the gate ("GC39" is C39), a bare "G" or "N/A" when none was entered
function gateName(g) {
    g = (g || '').trim().toUpperCase();
    if (!g || g === 'G' || g === 'N/A') return '';
    const m = /^G([A-Z]\d+[A-Z]?)$/.exec(g);
    return m ? m[1] : g;
}
const sameAp = (code, id) => !!code && (code === id || (id.length === 4 && id[0] === 'K' && code === id.slice(1)) || (code.length === 4 && code[0] === 'K' && code.slice(1) === id));
const pad = (n) => (n < 10 ? '0' : '') + n;
function hhmm(t) {
    if (!t) return '';
    const d = new Date(t * 1000);
    return st.utc ? `${pad(d.getUTCHours())}${pad(d.getUTCMinutes())}Z` : `${pad(d.getHours())}:${pad(d.getMinutes())}`;
}
function mmss(sec) { sec = Math.max(0, Math.round(sec)); return `${Math.floor(sec / 60)}:${pad(sec % 60)}`; }
const compass = (deg) => ['N', 'NE', 'E', 'SE', 'S', 'SW', 'W', 'NW'][Math.round(((deg % 360) + 360) % 360 / 45) % 8];
function fmtAlt(a) {
    if (a == null) return '';
    if (a === 'ground') return 'ground';
    return a >= 18000 ? `FL${Math.round(a / 100)}` : `${Math.round(a / 100) * 100 >= 1000 ? (Math.round(a / 100) * 100).toLocaleString('en-US') : Math.round(a)} ft`;
}
function apLabel(code) {
    if (!code) return '';
    const n = st.names[code];
    return n ? n[0] : '';
}
function wantName(code) { if (code && /^[A-Z0-9]{3,4}$/.test(code) && !(code in st.names)) st.asked.add(code); }
function now() { return st.rep ? st.rep.t : st.B && st.B.now > 0 ? st.B.now : Date.now() / 1000; }

// ---- the module -------------------------------------------------------------------------
async function startMap() {
    const canvas = $('#surface'), ctx = canvas.getContext('2d'), box = $('#mapbox');
    let X = null;
    const str = (p, n) => new TextDecoder('latin1').decode(new Uint8Array(X.memory.buffer, p, n));
    const give = (id, b) => { const q = X.alloc(b.byteLength); new Uint8Array(X.memory.buffer, q, b.byteLength).set(new Uint8Array(b)); X.fetched(id, q, b.byteLength, 200); };
    const done = (id, req, peek) => req
        .then((r) => (r.ok ? r.arrayBuffer() : Promise.reject(r.status)))
        .then((b) => { if (peek) { try { peek(JSON.parse(new TextDecoder().decode(b))); } catch (e) { /* not JSON */ } } give(id, b); },
            (e) => X.fetched(id, 0, 0, typeof e === 'number' ? e : 0));
    const env = {
        fetch: (id, p, n) => {
            const url = str(p, n);
            // the FAA data: the module reads it, and so does this page
            const peek = /^extras\/flights\.json/.test(url) ? (j) => { if (!st.rep) { st.FL = j; render(); } } : null;
            done(id, fetch(url, { cache: id & 0x80000000 ? 'no-store' : 'default' }).then((r) => { if (peek && !r.ok) { st.noFL = true; render(); } return r; }), peek);
        },
        post: (id, p, n, b, bn) => done(id, fetch(str(p, n), { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: str(b, bn) })),
        store: (p, n) => { if (!st.rep) try { localStorage.setItem('wasm1090-board-map', str(p, n)); } catch (e) { /* private mode */ } },
        log: (p, n) => console.log(str(p, n)),
        cursor: (k) => { canvas.style.cursor = ['default', 'pointer', 'grabbing'][k] || 'default'; },
        open: (p, n) => { location.href = str(p, n); },
        page: (k, p, n) => { if (k === 3) { st.sel = str(p, n); render(); } },   // 3: the aircraft clicked on the map
    };
    const { instance } = await WebAssembly.instantiateStreaming(fetch(BOARD_FILES.wasm), { env });
    X = instance.exports;
    st.X = X;
    let routes = typeof routeApiUrl === 'string' ? routeApiUrl : '';
    if (location.protocol === 'http:' && routes === 'https://adsb.im/api/0/routeset') routes = 'http://adsb.im/api/0/routeset';
    let saved = '';
    try { saved = (localStorage.getItem('wasm1090-board-map') || '').replace(/[^\w=&-]/g, ''); } catch (e) { /* private mode */ }
    if (!saved) saved = 'lb=1&ov=4&dk=1&v=6';   // labels on, runways drawn, dark map
    if (st.rep) saved += '&hm=0';   // the replay loads the history it needs itself
    const cfg = new TextEncoder().encode(`basemap=${BOARD_FILES.basemap}\ndb=${databaseFolder}\nclassic=classic.html\nosm=osm\nchunks=chunks\n`
        + `routes=${routes}\nroutes_on=${typeof useRouteAPI !== 'undefined' && useRouteAPI ? 1 : 0}\nsettings=${saved}\n`
        + `fisb=0\naero=${BOARD_FILES.aero}\nobstacles=${BOARD_FILES.obstacles}\nepoch=${Date.now() - performance.now()}\nembed=1\n`);
    new Uint8Array(X.memory.buffer, X.config_buf(), cfg.length).set(cfg);
    X.init(cfg.length);
    let w = 0, h = 0;
    const size = () => {
        const d = devicePixelRatio || 1, r = box.getBoundingClientRect();
        w = canvas.width = Math.max(1, Math.round(r.width * d)); h = canvas.height = Math.max(1, Math.round(r.height * d));
        X.resize(w, h, d);
    };
    new ResizeObserver(size).observe(box);
    size();
    const at = (e, f) => { const d = devicePixelRatio || 1; f(e.offsetX * d, e.offsetY * d); };
    const touch = (e) => (e.pointerType === 'touch' ? 1 : 0);
    canvas.onpointerdown = (e) => { canvas.setPointerCapture(e.pointerId); at(e, (x, y) => X.pointer(0, e.pointerId, x, y, touch(e))); };
    canvas.onpointermove = (e) => at(e, (x, y) => X.pointer(1, e.pointerId, x, y, touch(e)));
    canvas.onpointerup = (e) => at(e, (x, y) => X.pointer(2, e.pointerId, x, y, touch(e)));
    canvas.onpointercancel = (e) => at(e, (x, y) => X.pointer(3, e.pointerId, x, y, touch(e)));
    canvas.onpointerleave = (e) => { if (e.pointerType === 'mouse') X.pointer(4, e.pointerId, 0, 0); };
    canvas.addEventListener('wheel', (e) => { e.preventDefault(); at(e, (x, y) => X.wheel(x, y, e.deltaY * (e.deltaMode ? 33 : 1))); }, { passive: false });
    canvas.oncontextmenu = (e) => e.preventDefault();
    let last = 0;
    const tick = (t) => {
        if (st.rep) { replayTick(Math.min(1, (t - last) / 1000)); X.replay_at(st.rep.t); last = t; }
        if (X.frame(t) && w * h * 4 <= X.memory.buffer.byteLength) ctx.putImageData(new ImageData(new Uint8ClampedArray(X.memory.buffer, X.fb(), w * h * 4), w, h), 0, 0);
        requestAnimationFrame(tick);
    };
    requestAnimationFrame(tick);
}

function query(fn, s) {
    const X = st.X, b = new TextEncoder().encode(s.slice(0, 250));
    new Uint8Array(X.memory.buffer, X.q_buf(), b.length).set(b);
    const p = fn(b.length), m = new Uint8Array(X.memory.buffer, p);
    let n = 0; while (m[n]) n++;
    return new TextDecoder('latin1').decode(m.subarray(0, n));
}
function poll() {
    if (!st.X) return;
    if (st.rep) st.X.replay_at(st.rep.t);
    try { st.B = JSON.parse(query(st.X.board_json, st.id)); } catch (e) { console.warn('board_json', e); return; }
    if (!st.id && st.B.ready === 1) {   // no airport chosen: the busiest one near the receiver
        const busy = st.B.busy || [];
        if (busy.length) { choose(busy[0][0], true); return; }
        const faa = (st.FL && st.FL.airports) || [];   // else an airport the FAA sends an ATIS for
        if (faa.length) { choose(faa[0][0], true); return; }
    }
    if (st.B.ap && st.viewSet !== st.B.ap.id) {   // the map goes to the airport once it is known
        st.viewSet = st.B.ap.id;
        st.X.view_to(st.B.ap.lat, st.B.ap.lon, fitZoom(st.B.ap));
    }
    if (st.asked.size && st.B.ready === 1) {
        const codes = [...st.asked].slice(0, 40);
        try { Object.assign(st.names, JSON.parse(query(st.X.ap_names, codes.join(' ')))); } catch (e) { /* ignore */ }
        for (const c of codes) { st.asked.delete(c); if (!(c in st.names)) st.names[c] = null; }
    }
    render();
}
function fitZoom(ap) {
    let ext = 0.6;   // nm from the reference point to the furthest runway end
    for (const r of ap.rw) for (const [la, lo] of [[r[2], r[3]], [r[4], r[5]]]) {
        const dx = (lo - ap.lon) * 60 * Math.cos(ap.lat * Math.PI / 180), dy = (la - ap.lat) * 60;
        ext = Math.max(ext, Math.hypot(dx, dy));
    }
    const px = Math.min($('#mapbox').clientWidth, $('#mapbox').clientHeight) / 2 * 0.85;
    // metres per CSS pixel at zoom z: 156543 cos(lat) / 2^z
    const z = Math.log2(156543 * Math.cos(ap.lat * Math.PI / 180) * px / (ext * 1852));
    return Math.max(11, Math.min(16.5, z));
}

// TBFM metering (metering.json) and the rest of the FAA's traffic management data (nas.json): optional
async function pollNas() {
    for (const [k, url] of [['MT', 'extras/metering.json'], ['NAS', 'extras/nas.json']]) {
        try { const r = await fetch(url, { cache: 'no-store' }); if (r.ok) st[k] = await r.json(); } catch (e) { /* none */ }
    }
    render();
}
async function pollFaa() {
    try { const r = await fetch('extras/faa.json', { cache: 'no-store' }); if (r.ok) { st.FAA = await r.json(); render(); } } catch (e) { /* none */ }
}

// ---- choosing the airport -------------------------------------------------------------
function choose(id, auto) {
    id = (id || '').toUpperCase().replace(/[^A-Z0-9]/g, '');
    if (!id) return;
    if (st.X && st.B && st.B.ready === 1 && id.length === 3) {   // OKC -> KOKC when that is the airport
        try { const j = JSON.parse(query(st.X.board_json, `K${id}`)); if (j.ap) id = j.ap.id; } catch (e) { /* keep it */ }
    }
    st.id = id; st.sel = ''; st.selKey = ''; st.viewSet = ''; st.lastDep = st.lastArr = '';
    if (st.X) st.X.select_hex(writeQ(''), 0);
    $('#pickin').value = '';
    if (!auto) { try { localStorage.setItem('wasm1090-board-ap', id); } catch (e) { /* private mode */ } }
    const q = new URLSearchParams(location.search); q.set('airport', id);
    history.replaceState(null, '', `${location.pathname}?${q}`);
    links(id);
    if (st.rep) { st.rep.data = null; replayLoad(); }
    poll();
}
function links(id) {
    $('#backlink').href = `./?airport=${id}`; $('#loglink').href = `log.html?view=moves&ap=${id}`;
    $('#rep-live').href = `board.html?airport=${id}`;
    document.title = `${id} ${st.rep ? 'replay' : 'departures and arrivals'}`;
}
$('#replink').onclick = (e) => { e.preventDefault(); location.href = `board.html?${st.id ? `airport=${st.id}&` : ''}t=${Math.round(Date.now() / 1000) - 3600}`; };
$('#pick').onsubmit = (e) => { e.preventDefault(); choose($('#pickin').value); };
$('#tzbtn').onclick = () => { st.utc = !st.utc; try { localStorage.setItem('wasm1090-board-utc', st.utc ? '1' : '0'); } catch (e) { /* */ } render(); };
$('#sel-close').onclick = () => { st.sel = ''; st.selKey = ''; if (st.X) st.X.select_hex(writeQ(''), 0); render(); };
for (const b of document.querySelectorAll('.mapbtns button')) {
    b.onclick = () => { const ap = st.B && st.B.ap; if (ap && st.X) st.X.view_to(ap.lat, ap.lon, b.dataset.z === '15' ? fitZoom(ap) : +b.dataset.z); };
}
document.addEventListener('click', (e) => {
    const tr = e.target.closest('tr[data-hex], g[data-key]');
    if (tr) { select(tr.dataset.hex, tr.dataset.key); return; }
    if (e.target.closest('.atis-text')) e.target.closest('.atis-text').classList.toggle('open');
});
function select(hex, key) {
    st.sel = hex || `key:${key}`;
    st.selKey = key || '';   // the row's flight: one aircraft can be on both boards, arriving and leaving again
    if (st.X) { const a = hex ? liveByHex(hex) : null; st.X.select_hex(writeQ(/^~?[0-9a-f]{6}$/i.test(hex || '') ? hex : ''), a && a.lat != null ? 1 : 0); }
    render();
}
function writeQ(s) { const b = new TextEncoder().encode(s); new Uint8Array(st.X.memory.buffer, st.X.q_buf(), b.length).set(b); return b.length; }

// ---- the live aircraft from board_json ------------------------------------------------
function liveList() {
    if (!st.B || !st.B.ac) return [];
    return st.B.ac.map((r) => ({
        // source FAA: seen by the FAA's surface radar (ASDE-X, ASSC), not by this receiver; a few have no address
        hex: r[0] || (r[22] === 'FAA' ? `faa-${r[1]}` : ''), flight: (r[1] || '').trim(), reg: r[2], type: r[3], typeLong: r[4], lat: r[5], lon: r[6], alt: r[7], gs: r[8], track: r[9],
        rate: r[10], dir: r[11], squawk: r[12], route: r[13], emerg: r[14], cat: r[15], seen: r[16], dist: r[17], ex: r[18], ey: r[19],
        desc: r[20], mil: r[21], src: r[22],
    }));
}
let LIVE = [];
const liveByHex = (hex) => LIVE.find((a) => a.hex === hex);
const liveByCs = (cs) => (cs ? LIVE.find((a) => a.flight === cs) : null);

// where an aircraft is on the airport: on a runway (which end it faces), or taxiing or parked
function onGround(a, ap) {
    if (a.lat == null || a.dist == null || a.dist > 3) return false;
    if (a.alt === 'ground') return true;
    return typeof a.alt === 'number' && a.alt - ap.elev < 150 && (a.gs == null || a.gs < 50);
}
function surface(a, ap) {
    const cl = Math.cos(ap.lat * Math.PI / 180);
    for (const r of ap.rw) {
        const x1 = (r[3] - ap.lon) * 60 * cl, y1 = (r[2] - ap.lat) * 60, x2 = (r[5] - ap.lon) * 60 * cl, y2 = (r[4] - ap.lat) * 60;
        const len = Math.hypot(x2 - x1, y2 - y1); if (len < 0.05) continue;
        const ux = (x2 - x1) / len, uy = (y2 - y1) / len, tx = a.ex - x1, ty = a.ey - y1;
        const along = tx * ux + ty * uy, off = Math.abs(tx * uy - ty * ux), half = ((r[7] || 100) / 2 + 40) / 6076;
        if (along < -0.03 || along > len + 0.03 || off > half) continue;
        let end = r[0];
        if (a.track != null) {
            const s = Math.sin(a.track * Math.PI / 180), c = Math.cos(a.track * Math.PI / 180), al = s * ux + c * uy;
            if (Math.abs(al) > 0.8) end = al > 0 ? r[0] : r[1];
            else return { kind: 'cross', rwy: `${r[0]}/${r[1]}` };
        }
        return { kind: 'rwy', rwy: end };
    }
    return { kind: a.gs != null && a.gs >= 4 ? 'taxi' : 'parked' };
}

// ---- the ATIS ------------------------------------------------------------------------
function parseAtis(all, ap) {
    const o = {};
    // An airport with an arrival and a departure ATIS sends both, two spaces apart, each with the same
    // weather: the weather is read from the first that has any, the runways in use from both.
    const txt = all.split('  ').find((x) => /KT\b|\bA\d{4}\b/.test(x)) || all;
    let m = /\b(\d{3}|VRB)(\d{2,3})(?:G(\d{2,3}))?KT\b/.exec(txt);
    if (m) o.wind = { dir: m[1] === 'VRB' ? null : +m[1], spd: +m[2], gust: m[3] ? +m[3] : 0 };
    else if (/\b00000KT\b/.test(txt)) o.wind = { dir: null, spd: 0, gust: 0 };
    m = /\s(M?\d{1,2}(?:\/\d)?|\d \d\/\d)SM\b/.exec(txt);
    if (m) o.vis = m[1];
    const sky = [...txt.matchAll(/\b(FEW|SCT|BKN|OVC|VV)(\d{3})(CB|TCU)?\b/g)].map((x) => [x[1], +x[2] * 100, x[3] || '']);
    o.sky = sky;
    if (/\b(CLR|SKC)\b/.test(txt)) o.clear = true;
    m = /\s(M?\d{2})\/(M?\d{2})\s/.exec(txt);
    if (m) { const n = (s) => (s[0] === 'M' ? -1 : 1) * +s.replace('M', ''); o.temp = n(m[1]); o.dew = n(m[2]); }
    m = /\bA(\d{4})\b/.exec(txt);
    if (m) o.alt = (+m[1] / 100).toFixed(2);
    const wxm = txt.match(/\s([-+]?(?:VC)?(?:TS|SH|FZ)?(?:RA|SN|DZ|BR|FG|HZ|GR|GS|PL|SG|UP)+)\s/);
    if (wxm) o.wx = wxm[1];
    // ceiling and the flight category
    const ceil = sky.filter((s) => ['BKN', 'OVC', 'VV'].includes(s[0])).map((s) => s[1])[0];
    o.ceil = ceil;
    let vis = 99;
    const frac = (f) => (f.includes('/') ? +f.split('/')[0] / +f.split('/')[1] : +f);
    if (o.vis) { const v = o.vis.replace('M', ''); vis = v.includes(' ') ? +v.split(' ')[0] + frac(v.split(' ')[1]) : frac(v); }
    const c = ceil == null ? 99999 : ceil;
    o.cat = c < 500 || vis < 1 ? 'LIFR' : c < 1000 || vis < 3 ? 'IFR' : c <= 3000 || vis <= 5 ? 'MVFR' : 'VFR';
    if (!o.vis && ceil == null && !o.clear && !sky.length) o.cat = '';
    // runways in use: sentences about landing, approaches or departures; only runway names of this airport
    const names = new Set(); for (const r of ap ? ap.rw : []) { names.add(r[0]); names.add(r[1]); }
    const arr = new Set(), dep = new Set(), closed = new Set();
    for (const sentence of all.split(/\.\s+|\.\.\./)) {
        if (!/RWY|RY\b|RUNWAY/.test(sentence) || /FREQ/.test(sentence)) continue;
        const toks = [...sentence.matchAll(/\b(0?[1-9]|[12]\d|3[0-6])([LRC]?)\b/g)].map((x) => (x[1].length === 1 ? `0${x[1]}` : x[1]) + x[2]).filter((t) => names.has(t) || names.has(t.replace(/^0/, '')));
        const fix = (t) => (names.has(t) ? t : t.replace(/^0/, ''));
        // equipment out of service ("ILS RWY 18R OTS", "RUNWAY 8 VOR APPROACH OTS") says nothing about which runways are in use
        if (/\b(OTS|U\/S|UNSVC|UNUSABLE|UNAVBL|UNAVAILABLE|OUT OF SERVICE|INOP)\b/.test(sentence)) continue;
        if (/CLSD|CLOSED/.test(sentence)) {
            // only a runway that is itself closed: "RWY 18R CLSD", not "TWY K CLSD BTN RWY 18R AND TWY M"
            for (const c of sentence.matchAll(/\b(?:RWYS?|RY|RUNWAYS?)\s+((?:\d{1,2}[LRC]?(?:\s*\/\s*|\s*,\s*|\s+AND\s+)?)+?)\s*(?:IS\s+|ARE\s+)?(?:CLSD|CLOSED)\b/g))
                for (const x of c[1].matchAll(/\d{1,2}[LRC]?/g)) { const t = (x[0].length === 1 || /^\d[LRC]$/.test(x[0]) ? '0' : '') + x[0]; if (names.has(t) || names.has(t.replace(/^0/, ''))) closed.add(fix(t)); }
            continue;
        }
        const both = /\bIN USE\b/.test(sentence) && !/\b(LDG|LNDG|LANDING|DEPG|DEP|DEPARTING|DEPARTURES?)\b/.test(sentence) || /\b(LDG AND DEPG|LNDG AND DEPG|LANDING AND DEPARTING)\b/.test(sentence);
        const isArr = both || /\b(LDG|LNDG|LANDING|APCHS?|APPROACH(ES)?|ARR|ARRIVALS?|ILS|RNAV|VISUAL|VISA|VIS APCH)\b/.test(sentence);
        const isDep = both || /\b(DEPG|DEP|DEPARTING|DEPARTURES?|TKOF|TAKEOFF|TAKE OFF)\b/.test(sentence);
        if (isArr) toks.forEach((t) => arr.add(fix(t)));
        if (isDep) toks.forEach((t) => dep.add(fix(t)));
    }
    o.arr = [...arr]; o.dep = [...dep]; o.closed = [...closed];
    return o;
}

// ---- building the boards ----------------------------------------------------------------
function buildBoards(ap) {
    const id = ap ? ap.id : st.id, t = now(), FL = st.FL || {}, B = st.B || {};
    const dep = new Map(), arr = new Map();
    const get = (map, cs, hex) => {
        cs = (cs || '').trim();
        let r = (cs && map.get(cs)) || (hex && [...map.values()].find((x) => x.hex === hex));
        if (!r) { r = { cs: cs || hex, hex: hex || '' }; map.set(cs || hex, r); }
        if (hex && !r.hex) r.hex = hex;
        return r;
    };
    for (const f of FL.flights || []) {
        if (sameAp(f[3], id)) {
            const r = get(dep, f[0], f[1]); r.plan = 1; r.type = r.type || f[2]; r.to = f[4]; r.est = f[5] || 0; r.edct = f[12] || 0; r.eta = f[7];
            if (f[6] && f[5]) r.act = r.act || f[5];
            if (f[8] === 2 && !f[6]) r.cancel = 1;
            wantName(f[4]);
        }
        if (sameAp(f[4], id)) {
            const r = get(arr, f[0], f[1]); r.plan = 1; r.type = r.type || f[2]; r.from = f[3]; r.eta = f[7] || 0; r.etd = f[5]; r.departed = f[6];
            if (f[8] === 1 && f[7]) r.act = r.act || f[7];
            if (f[8] === 2) r.cancel = 1;
            if (f[11]) r.divFrom = f[11];
            wantName(f[3]);
        } else if (f[11] && sameAp(f[11], id)) {   // was coming here, now going elsewhere
            const r = get(arr, f[0], f[1]); r.plan = 1; r.type = r.type || f[2]; r.from = f[3]; r.eta = f[7] || 0; r.divTo = f[4];
            wantName(f[3]); wantName(f[4]);
        }
    }
    for (const c of FL.cleared || []) {
        if (!sameAp(c[0], id)) continue;
        const r = get(dep, c[1], ''); r.type = r.type || c[2]; r.to = r.to || c[3]; r.clr = c[4]; r.gate = gateName(c[5]); r.sid = c[6];
        wantName(c[3]);
    }
    for (const e of FL.events || []) {
        if (!sameAp(e[0], id)) continue;
        const r = get(e[1] === 'D' ? dep : arr, e[2], e[3]);
        r.type = r.type || e[4]; r.rwy = e[5] || r.rwy; r.act = e[6]; r.faa = 1; r.reg = r.reg || e[9];
        if (e[1] === 'D') r.to = r.to || e[7]; else r.from = r.from || e[7];
        wantName(e[7]);
    }
    for (const e of FL.around || []) { const r = get(arr, e[2], e[3]); r.ga = Math.max(r.ga || 0, e[6]); r.gaRwy = e[5]; r.type = r.type || e[4]; }   // the replay's go-arounds
    for (const e of B.ev || []) {   // [kind, flight, hex, type, runway, t, src]
        if (st.rep && (e[5] > t || (e[0] === 3 && FL.around))) continue;
        if (e[0] === 2) { const r = get(dep, e[1], e[2]); r.type = r.type || e[3]; r.rwy = r.rwy || e[4]; r.act = r.act || e[5]; r.seen = 1; }
        else if (e[0] === 1) { const r = get(arr, e[1], e[2]); r.type = r.type || e[3]; r.rwy = r.rwy || e[4]; if (!r.act || Math.abs(r.act - e[5]) < 1800) r.act = Math.max(r.act || 0, e[5]); r.seen = 1; }
        else if (e[0] === 3) { const r = get(arr, e[1], e[2]); r.ga = Math.max(r.ga || 0, e[5]); r.gaRwy = e[4]; }
    }
    // the replay knows what comes next: those yet to leave or land, at the time they did
    for (const e of [...(FL.later || []), ...(st.rep ? (B.ev || []).filter((x) => x[5] > t && x[0] < 3).map((x) => [id, x[0] === 2 ? 'D' : 'A', x[1], x[2], x[3], x[4], x[5], '', '', '']) : [])]) {
        const r = get(e[1] === 'D' ? dep : arr, e[2], e[3]);
        if (r.act || r.soon) continue;
        r.soon = e[6]; r.plan = 1; r.type = r.type || e[4]; r.rwy = r.rwy || e[5]; r.reg = r.reg || e[9];
        if (e[1] === 'D') { r.est = e[6]; r.to = r.to || e[7]; } else { r.eta = e[6]; r.from = r.from || e[7]; }
        wantName(e[7]);
    }
    // TBFM: an arrival's meter fix, runway and scheduled times; a departure's, when this airport's
    // departures are metered to theirs. [callsign, from, to, type, fix, gate, runway, STA fix, ETA fix,
    // STA runway, ETA runway, delay s, flags, centres]
    const t0 = now();
    for (const m of (st.MT && st.MT.flights) || []) {
        const here = sameAp(m[2], id) ? arr : sameAp(m[1], id) ? dep : null;
        if (!here) continue;
        const when = m[9] || m[10] || m[7] || m[8];
        if (!here.has(m[0]) && (here === dep || !when || when < t0 - 1800 || when > t0 + 5 * 3600)) continue;   // new rows only for arrivals due soon
        const r = get(here, m[0], '');
        r.mt = { fix: m[4], gate: m[5], rwy: m[6], sta: m[7], eta: m[8], staR: m[9], etaR: m[10], delay: m[11], flags: m[12], by: m[13] };
        r.type = r.type || m[3];
        if (here === arr) { r.from = r.from || m[1]; if (!r.eta) r.eta = m[9] || m[10]; r.plan = 1; wantName(m[1]); }
    }
    // TFDM, the tower's flight data: [callsign, airport, D|A, from, to, state, off-block, runway time,
    // earliest runway time, taxi s, queue s, runway, fix, delay s, why, tmi]
    for (const f of (st.NAS && st.NAS.tfdm && st.NAS.tfdm.flights) || []) {
        if (!sameAp(f[1], id)) continue;
        const here = f[2] === 'D' ? dep : arr;
        if (!here.has(f[0]) && !(f[2] === 'D' && f[6] > t0 - 3600 && f[6] < t0 + 5 * 3600)) continue;
        const r = get(here, f[0], '');
        r.td = { state: f[5], obt: f[6], rwyT: f[7], earliest: f[8], taxi: f[9], queue: f[10], rwy: f[11], fix: f[12], delay: f[13], why: f[14], tmi: f[15] };
        if (f[2] === 'D') { r.to = r.to || f[4]; if (!r.est) r.est = f[6]; r.plan = 1; wantName(f[4]); }
        else { r.from = r.from || f[3]; if (!r.eta) r.eta = f[7]; }
    }
    // a ground stop's or delay program's slots: [element, callsign, from, to, controlled departure, controlled arrival, type, exempt]
    for (const sl of (st.NAS && st.NAS.flow && st.NAS.flow.slots) || []) {
        if (sameAp(sl[2], id) && dep.has(sl[1]) && sl[4] && !sl[7]) { const r = dep.get(sl[1]); r.slot = sl; if (!r.edct) r.edct = sl[4]; }
        if (sameAp(sl[3], id) && arr.has(sl[1])) arr.get(sl[1]).slot = sl;
    }
    const fin = {};
    for (const [rwy, list] of B.fin || []) for (const [hex, d, gs] of list) fin[hex] = { rwy, d, gs };
    for (const a of LIVE) {
        if (a.dir & 2) { const r = get(dep, a.flight, a.hex); r.live = a; }
        if (a.dir & 1) { const r = get(arr, a.flight, a.hex); r.live = a; }
        if (fin[a.hex] && !(a.dir & 1)) { const r = get(arr, a.flight, a.hex); r.live = a; }   // on final here, without a plan saying so
    }
    for (const m of [dep, arr]) for (const r of m.values()) { if (!r.live) r.live = (r.hex && liveByHex(r.hex)) || liveByCs(r.cs) || null; }
    // a go-around followed by a landing is a landing
    for (const r of arr.values()) if (r.ga && r.act && r.act > r.ga) r.ga = 0;

    // landed in the last 12 hours and not seen leaving: still on the ground, most likely, though not seen now
    const parked = [];
    if (ap) {
        const left = [...dep.values()].filter((d) => d.act);
        for (const r of arr.values()) {
            if (!r.act || r.act > t || t - r.act > 12 * 3600 || r.divTo) continue;
            const a = r.live;
            if (a && a.lat != null && a.seen < 120) continue;   // seen: listed from where it is, or it has left
            if (left.some((d) => d.act > r.act && ((r.hex && d.hex === r.hex) || (d.cs && d.cs === r.cs)))) continue;
            parked.push(r);
        }
        parked.sort((x, y) => y.act - x.act);
    }

    const deps = [], arrs = [];
    for (const r of dep.values()) {
        const a = r.live, g = a && ap && onGround(a, ap);
        if (a && !r.type) r.type = a.type;
        r.when = r.act || (r.edct > t ? r.edct : 0) || r.est || r.clr || (g ? t : 0);
        if (r.act) { if (t - r.act > 90 * 60) continue; }
        else if (r.cancel) { if (Math.abs(t - r.est) > 2 * 3600) continue; }
        else if (!g && !r.clr) { if (!r.when || r.when < t - 3 * 3600 || r.when > t + 5 * 3600) continue; if (!r.plan) continue; }
        r.status = depStatus(r, a, g, ap, t);
        deps.push(r);
    }
    let landOn = [];
    if (ap) {
        const row = ((st.FL && st.FL.airports) || []).find((x) => sameAp(x[0], st.id));
        const use = runwaysInUse(ap, row && row[3] ? { w: parseAtis(row[3], ap) } : null, t);
        landOn = [...use.arr].filter((x) => !use.closed.has(x));
    }
    for (const r of arr.values()) {
        const a = r.live, g = a && ap && onGround(a, ap);
        if (a && !r.type) r.type = a.type;
        let eta = (r.mt && (r.mt.staR || r.mt.etaR)) || r.eta;
        r.pred = null;
        if (a && !g && !r.act && !r.soon && !fin[a.hex] && !(r.mt && r.mt.rwy) && a.dist != null && a.dist < 250) r.pred = predictLanding(a, ap, landOn, t);
        if (a && !g && a.gs > 60 && a.dist != null && !r.soon) {
            r.etaCalc = r.pred ? r.pred.t : t + (fin[a.hex] ? fin[a.hex].d : a.dist * 1.15 + 4) / a.gs * 3600 + 60;
            if (!eta || fin[a.hex]) eta = r.etaCalc;
        }
        r.when = r.act || eta || r.ga || 0;
        r.fin = a ? fin[a.hex] : null;
        if (r.act) { if (t - r.act > 90 * 60 && !g) continue; }
        else if (r.ga && t - r.ga < 1200) { /* keep */ }
        else if (!a) { if (!r.when || r.when < t - 25 * 60 || r.when > t + 5 * 3600) continue; }
        else if (!r.plan && !r.fin && !(a.dir & 1)) continue;
        r.status = arrStatus(r, a, g, ap, t);
        const mn = meterNote(r);
        if (mn && !r.status.past && !['final', 'rwy', 'taxi', 'ga', 'bad'].includes(r.status.cls)) r.status.sub = [r.status.sub, mn].filter(Boolean).join(' · ');
        arrs.push(r);
    }
    const byWhen = (x, y) => (x.when || 9e12) - (y.when || 9e12);
    deps.sort(byWhen); arrs.sort(byWhen);
    // keep the last few that have left or landed above the upcoming ones
    const trim = (list, isDone) => { const done = list.filter(isDone), rest = list.filter((r) => !isDone(r)); return [...done.slice(-6), ...rest].slice(0, 70); };
    return { deps: trim(deps, (r) => r.status.past), arrs: trim(arrs, (r) => r.status.past), allDeps: deps, allArrs: arrs, fin, parked };
}

function depStatus(r, a, g, ap, t) {
    if (r.cancel && !r.act) return { text: 'Cancelled', cls: 'bad', done: 1 };
    if (a && g) {
        const s = surface(a, ap);
        if (s.kind === 'rwy') return a.gs > 30 ? { text: 'Take-off roll', cls: 'rwy', sub: `runway ${s.rwy} · ${Math.round(a.gs)} kt` } : { text: `On runway ${s.rwy}`, cls: 'rwy', sub: 'lined up' };
        if (s.kind === 'cross') return { text: 'Crossing runway', cls: 'taxi', sub: s.rwy };
        if (s.kind === 'taxi') return { text: 'Taxiing', cls: 'taxi', sub: `${Math.round(a.gs)} kt${r.sid ? ' · ' + r.sid : ''}` };
        if (r.act && t - r.act > 600) { /* an old departure, back again: fall through */ } else return { text: 'At gate', cls: 'ok', sub: r.gate ? `gate ${r.gate}` : (r.clr ? `cleared ${hhmm(r.clr)}` : '') };
    }
    if (!r.act && a && !g && a.alt !== 'ground' && a.dist != null && r.est > t + 300) {   // the same flight number on its way in
        return { text: 'Aircraft inbound', cls: 'sched', sub: `previous leg · ${Math.round(a.dist)} nm ${compass(Math.atan2(a.ex, a.ey) * 180 / Math.PI)} · ${fmtAlt(a.alt)}` };
    }
    if (!r.act && a && !g && a.alt !== 'ground' && a.dist != null && a.dist > 2) {   // airborne, the time it left not known
        return { text: 'Departed', cls: 'air', sub: `${fmtAlt(a.alt)} · ${Math.round(a.dist)} nm ${compass(Math.atan2(a.ex, a.ey) * 180 / Math.PI)}`, done: a.dist > 40, past: 1 };
    }
    if (r.act) {
        let sub = r.rwy ? `runway ${r.rwy}` : '';
        if (a && !g && a.dist != null && a.dist < 80) sub = `${fmtAlt(a.alt)} · ${Math.round(a.dist)} nm ${compass(Math.atan2(a.ex, a.ey) * 180 / Math.PI)}${a.rate > 300 ? ' · climbing' : ''}`;
        return { text: `Departed ${hhmm(r.act)}`, cls: t - r.act < 300 ? 'go' : 'done', sub, done: t - r.act >= 300, past: 1 };
    }
    const td = r.td;
    if (td && !r.act && !(a && g)) {
        const parts = [td.rwyT ? `runway ${hhmm(td.rwyT)}${td.rwy ? ' ' + td.rwy : ''}` : td.rwy ? `runway ${td.rwy}` : '',
            td.queue >= 120 ? `queue ${Math.round(td.queue / 60)} min` : '', td.delay >= 60 ? `delay ${Math.round(td.delay / 60)} min${td.tmi ? ' (' + td.tmi + ')' : ''}` : ''].filter(Boolean);
        if (/TAXI_OUT/.test(td.state)) return { text: 'Taxiing', cls: 'taxi', sub: parts.join(' · ') || tdState(td.state) };
        if (td.state === 'AT_STAND' && td.obt && td.obt < t + 1800) return { text: 'At gate', cls: 'ok', sub: [r.gate ? `gate ${r.gate}` : '', ...parts].filter(Boolean).join(' · ') };
        if (parts.length && !(r.edct && r.edct > t - 300)) {
            const s = r.clr ? { text: 'Cleared', cls: 'ok' } : r.est && t > r.est + 15 * 60 ? { text: 'Delayed', cls: 'warn' } : r.est && r.est - t < 20 * 60 ? { text: 'Departing soon', cls: 'ok' } : { text: 'Scheduled', cls: 'sched' };
            return { ...s, sub: parts.join(' · ') };
        }
    }
    if (r.edct && r.edct > t - 300) return { text: `EDCT ${hhmm(r.edct)}`, cls: 'warn', sub: r.est ? `${Math.round((r.edct - r.est) / 60)} min delay program` : 'delay program' };
    if (r.clr) return { text: 'Cleared', cls: 'ok', sub: [r.sid, r.gate ? `gate ${r.gate}` : ''].filter(Boolean).join(' · ') || `at ${hhmm(r.clr)}` };
    if (r.est && t > r.est + 15 * 60) return { text: 'Delayed', cls: 'warn', sub: `was due ${hhmm(r.est)}` };
    if (r.est && r.est - t < 20 * 60) return { text: 'Departing soon', cls: 'ok' };
    return { text: 'Scheduled', cls: 'sched' };
}

function arrStatus(r, a, g, ap, t) {
    if (r.cancel && !r.act && !a) return r.when > t + 600 ? { text: 'Cancelled', cls: 'bad', done: 1 } : { text: 'No longer tracked', cls: 'done', sub: 'the FAA dropped its flight plan', done: 1 };
    if (r.divTo) return { text: `Diverted`, cls: 'bad', sub: `to ${r.divTo}${apLabel(r.divTo) ? ' ' + apLabel(r.divTo) : ''}`, done: 1 };
    if (a && g) {
        const s = surface(a, ap);
        const when = r.act ? `landed ${hhmm(r.act)}` : 'on the ground';
        if (s.kind === 'rwy') return { text: a.gs > 30 ? 'Landing roll' : `On runway ${s.rwy}`, cls: 'rwy', sub: `${when}${a.gs ? ' · ' + Math.round(a.gs) + ' kt' : ''}` };
        if (s.kind === 'cross') return { text: 'Crossing runway', cls: 'taxi', sub: s.rwy };
        if (s.kind === 'taxi') return { text: 'Taxiing in', cls: 'taxi', sub: `${when} · ${Math.round(a.gs)} kt` };
        return { text: 'Arrived', cls: 'ok', sub: `${when}${r.rwy ? ' · rwy ' + r.rwy : ''}`, done: 1, past: 1 };
    }
    if (r.ga && t - r.ga < 1200) return { text: 'Go-around', cls: 'ga', sub: `${r.gaRwy ? 'runway ' + r.gaRwy + ' · ' : ''}${hhmm(r.ga)}` };
    if (r.act && !(a && r.fin && t - r.act > 300)) return { text: `Landed ${hhmm(r.act)}`, cls: t - r.act < 300 ? 'go' : 'done', sub: r.rwy ? `runway ${r.rwy}` : '', done: t - r.act >= 300, past: 1 };
    if (a && r.fin) {
        const sec = r.fin.gs > 40 ? r.fin.d / r.fin.gs * 3600 : 0;
        const sub = `${r.fin.d.toFixed(1)} nm${sec ? ' · ' + mmss(sec) : ''} · ${fmtAlt(a.alt)}`;
        return r.fin.d <= 8 ? { text: `Final ${r.fin.rwy}`, cls: 'final', sub } : { text: 'Approach', cls: 'air', sub: `lined up ${r.fin.rwy} · ${sub}` };
    }
    if (a && a.dist != null && a.alt !== 'ground') {
        const agl = typeof a.alt === 'number' ? a.alt - ap.elev : null;
        const where = `${Math.round(a.dist)} nm ${compass(Math.atan2(a.ex, a.ey) * 180 / Math.PI)} · ${fmtAlt(a.alt)}`;
        if (a.dist < 20 && agl != null && agl < 6000) return { text: 'Approach', cls: 'air', sub: where };
        if (a.rate != null && a.rate < -500) return { text: 'Descending', cls: 'air', sub: where };
        return { text: 'En route', cls: 'air', sub: `${where}${a.gs ? ' · ' + Math.round(a.gs) + ' kt' : ''}` };
    }
    if (r.divFrom) return { text: 'Diverted here', cls: 'warn', sub: `was going to ${r.divFrom}` };
    if (r.departed) return { text: 'En route', cls: 'air', sub: r.from ? `from ${r.from}` : '' };
    if (r.etd && r.etd > t) return { text: 'Scheduled', cls: 'sched', sub: `departs ${hhmm(r.etd)}` };
    return { text: 'Expected', cls: 'sched' };
}

// ---- drawing ------------------------------------------------------------------------------
function flightCell(r) {
    const a = r.live, al = airline(r.cs);
    let reg = (a && a.reg) || r.reg || ''; if (reg === r.cs) reg = '';
    return `<td><span class="fl">${al && al.name ? `<span class="al" style="background:${al.col}">${al.code}</span>` : ''}${esc(r.cs)}</span>${r.faa ? '<span class="src" title="Reported by the FAA">FAA</span>' : ''}`
        + `<span class="two">${esc([al ? al.name : '', reg].filter(Boolean).join(' · '))}</span></td>`;
}
function apCell(code) {
    return `<td class="ap"><b>${esc(code || '—')}</b><span class="two" title="${esc(apLabel(code))}">${esc(apLabel(code))}</span></td>`;
}
function typeCell(r) {
    const a = r.live;
    return `<td class="ac hide-s">${esc(r.type || (a && a.type) || '')}<span class="two">${esc((a && a.typeLong) || (st.rep && st.rep.data && st.rep.data.types[r.type]) || '')}</span></td>`;
}
function statusCell(s) {
    return `<td class="st"><span class="pill ${s.cls}">${esc(s.text)}</span>${s.sub ? `<span class="two">${esc(s.sub)}</span>` : ''}</td>`;
}
function timeCell(r, kind, t) {
    let main = r.when, note = '';
    if (kind === 'D') {
        if (r.act) note = 'actual';
        else if (r.soon) note = 'leaves';
        else if (r.edct && r.edct > t - 300) { main = r.edct; note = r.est ? `<s>${hhmm(r.est)}</s>` : 'EDCT'; }
        else if (r.est) note = 'estimated';
        else if (r.clr) note = 'cleared';
    } else {
        if (r.act) note = 'landed';
        else if (r.soon) note = 'lands';
        else if (r.fin) { main = r.etaCalc || r.when; note = r.eta && Math.abs(r.eta - main) > 120 ? `FAA ${hhmm(r.eta)}` : 'estimated'; }
        else if (r.mt && (r.mt.staR || r.mt.etaR)) { main = r.mt.staR || r.mt.etaR; note = r.mt.staR ? 'scheduled' : 'TBFM estimate'; }
        else if (r.etaCalc && (!r.eta || r.live)) { main = r.etaCalc || r.when; note = r.eta && Math.abs(r.eta - main) > 120 ? `FAA ${hhmm(r.eta)}` : r.pred ? `predicted ${r.pred.rwy}` : 'estimated'; }
        else if (r.eta) note = 'FAA estimate';
    }
    return `<td class="t">${main ? hhmm(main) : '—'}<small>${note}</small></td>`;
}
function rowAttrs(r, t) {
    const cls = [r.status.done ? 'done' : '', (r.hex && st.sel === r.hex) || st.sel === `key:${r.cs}` ? 'sel' : ''].filter(Boolean).join(' ');
    return `data-hex="${esc(r.hex || (r.live && r.live.hex) || '')}" data-key="${esc(r.cs)}"${cls ? ` class="${cls}"` : ''}`;
}

function renderBoards(ap, boards, t) {
    const dh = boards.deps.map((r, i) => {
        const prevDone = i > 0 && boards.deps[i - 1].status.past && !r.status.past;
        return `<tr ${rowAttrs(r, t)}${prevDone ? ' style="border-top:2px solid #3a4a6e"' : ''}>${timeCell(r, 'D', t)}${flightCell(r)}${apCell(r.to)}${typeCell(r)}`
            + `<td class="hide-m">${esc(r.gate || '')}</td><td class="hide-s ac">${esc(r.rwy || (r.td && r.td.rwy) || '')}${r.sid || (r.td && r.td.fix) ? `<span class="two">${esc(r.sid || 'via ' + r.td.fix)}</span>` : ''}</td>${statusCell(r.status)}</tr>`;
    }).join('') || `<tr class="empty"><td colspan="7">${emptyText('departures')}</td></tr>`;
    const ah = boards.arrs.map((r, i) => {
        const prevDone = i > 0 && boards.arrs[i - 1].status.past && !r.status.past;
        return `<tr ${rowAttrs(r, t)}${prevDone ? ' style="border-top:2px solid #3a4a6e"' : ''}>${timeCell(r, 'A', t)}${flightCell(r)}${apCell(r.from)}${typeCell(r)}`
            + `<td class="hide-m ac">${esc((!r.act && r.fin && r.fin.rwy) || r.rwy || (!r.act && r.mt && r.mt.rwy) || (r.td && r.td.rwy) || '')}${!r.act && !r.fin && !r.rwy && !(r.mt && r.mt.rwy) && !(r.td && r.td.rwy) && r.pred ? `<span class="pred" title="Predicted from the runways in use and where it is coming from">${esc(r.pred.rwy)}?</span>` : ''}${!r.act && r.mt && r.mt.fix ? `<span class="two" title="TBFM meter fix">${esc(r.mt.fix)}</span>` : ''}</td>${statusCell(r.status)}</tr>`;
    }).join('') || `<tr class="empty"><td colspan="6">${emptyText('arrivals')}</td></tr>`;
    if (dh !== st.lastDep) { $('#dep-rows').innerHTML = dh; st.lastDep = dh; }
    if (ah !== st.lastArr) { $('#arr-rows').innerHTML = ah; st.lastArr = ah; }
    const nd = boards.deps.filter((r) => !r.status.past && !r.status.done).length, na = boards.arrs.filter((r) => !r.status.past && !r.status.done).length;
    $('#dep-count').textContent = `${nd} upcoming`;
    $('#arr-count').textContent = `${na} upcoming`;
}
function emptyText(what) {
    if (st.rep) return st.rep.data || st.rep.err ? `No ${what} known around this time.` : 'Loading&hellip;';
    if (!st.B || st.B.ready === 0) return 'Loading&hellip;';
    if (!st.FL && !st.noFL) return 'Loading&hellip;';
    if (!st.FL) return `No ${what} seen here recently. With the FAA SWIM feeds (extras service) flight plans show here too.`;
    return `No ${what} in the FAA's flight plans or seen by this receiver.`;
}

function renderHeader(ap, boards, t) {
    $('#apcode').textContent = ap ? ap.id : st.id || '----';
    $('#apname').textContent = ap ? ap.name : st.B && st.B.ready === -1 ? 'Airport data (aero.bin) is not available' : st.B && st.B.ready === 1 && st.id ? `${st.id}: not a known airport` : 'Loading airports…';
    if (ap) {
        const longest = Math.max(0, ...ap.rw.map((r) => r[6] || 0));
        $('#apsub').textContent = [`elevation ${ap.elev.toLocaleString('en-US')} ft`, `${ap.rw.length} runway${ap.rw.length === 1 ? '' : 's'}${longest ? `, longest ${longest.toLocaleString('en-US')} ft` : ''}`,
            ap.dist != null ? `${Math.round(ap.dist)} nm ${compass(ap.brg)} of the receiver` : ''].filter(Boolean).join(' · ');
    } else $('#apsub').textContent = '';
    const evs = (st.B && st.B.ev) || [];
    const landed = boards.allArrs.filter((r) => r.act && t - r.act < 3600).length, left = boards.allDeps.filter((r) => r.act && t - r.act < 3600).length;
    const inbound = boards.allArrs.filter((r) => r.live && !(ap && onGround(r.live, ap)) && !r.act).length;
    const ground = ap ? LIVE.filter((a) => onGround(a, ap)).length : 0;
    const ga = evs.filter((e) => e[0] === 3 && t - e[5] < 3600).length;
    $('#counters').innerHTML = [[landed, 'arrived 1h'], [left, 'departed 1h'], [inbound, 'inbound'], [ground, 'on ground']].concat(ga ? [[ga, 'go-arounds']] : [])
        .map(([n, l]) => `<div class="counter"><b>${n}</b><span>${l}</span></div>`).join('');
    // the airport picker: the busiest airports near the receiver, and ones the FAA has data for
    const opts = new Map();
    for (const b of (st.B && st.B.busy) || []) opts.set(b[0], `${b[1]} · ${b[3]} arr ${b[4]} dep`);
    for (const a of (st.FL && st.FL.airports) || []) if (!opts.has(a[0])) opts.set(a[0], 'FAA ATIS');
    const html = [...opts].map(([k, v]) => `<option value="${esc(k)}">${esc(v)}</option>`).join('');
    if ($('#picklist').dataset.h !== html) { $('#picklist').innerHTML = html; $('#picklist').dataset.h = html; }
}

function renderAtis(ap) {
    const row = ((st.FL && st.FL.airports) || []).find((a) => sameAp(a[0], st.id));
    const box = $('#atis');
    if (st.rep && (!row || !row[3])) { box._html = ''; box.innerHTML = `<p class="muted">${st.rep.data || st.rep.err ? 'No ATIS kept for this time' : 'Loading&hellip;'}</p>`; return null; }
    if (!row || !row[3]) { box._html = ''; box.innerHTML = `<p class="muted">${st.FL ? 'No ATIS for this airport' : st.noFL ? 'No ATIS: the FAA SWIM feeds (extras service) are not set up' : 'Loading&hellip;'}</p>`; return null; }
    const w = parseAtis(row[3], ap);
    const letters = row[1] || '?';
    const wind = w.wind ? (w.wind.spd === 0 ? 'calm' : `${w.wind.dir == null ? 'VRB' : pad3(w.wind.dir) + '°'} ${w.wind.spd} kt${w.wind.gust ? ` gust ${w.wind.gust}` : ''}`) : '';
    const sky = w.sky.length ? w.sky.map((s) => `${s[0]} ${s[1].toLocaleString('en-US')}${s[2]}`).join(', ') : w.clear ? 'clear' : '';
    const items = [['Wind', wind], ['Visibility', w.vis ? `${w.vis} SM${w.wx ? ' ' + w.wx : ''}` : ''], ['Sky', sky],
        ['Temp / dew', w.temp != null ? `${w.temp}° / ${w.dew}° C` : ''], ['Altimeter', w.alt ? `${w.alt} inHg` : '']].filter((x) => x[1]);
    const html = `<div class="atis-top"><div class="atis-letter${letters.length > 2 ? ' two' : ''}" title="ATIS information">${esc(letters)}</div>`
        + `<dl class="wx">${items.map(([k, v]) => `<dt>${k}</dt><dd>${esc(v)}${k === 'Sky' && w.cat ? `<span class="cat ${w.cat}">${w.cat}</span>` : ''}</dd>`).join('')}</dl></div>`
        + `<div class="atis-text" title="Click to show all">${esc(row[3])}</div>`
        + `<small>issued ${hhmm(row[2])}${row[2] ? ` (${Math.round((now() - row[2]) / 60)} min ${st.rep ? 'earlier' : 'ago'})` : ''}</small>`;
    // rewrite only on a change, and keep the reader's place in a long ATIS (scrolled, or opened in full)
    if (box._html !== html) {
        const old = box.querySelector('.atis-text'), same = old && old.textContent === row[3];
        const top = old ? old.scrollTop : 0, open = old && old.classList.contains('open');
        box.innerHTML = html; box._html = html;
        const nu = box.querySelector('.atis-text');
        if (same) { if (open) nu.classList.add('open'); nu.scrollTop = top; }
    }
    return { w, row };
}
const pad3 = (n) => String(n).padStart(3, '0');

// ---- predicted runway and landing time -------------------------------------------------
// For an aircraft on its way in, not yet lined up and not metered by TBFM: of the landing
// runways in use, the one whose final approach it is nearest the start of (for parallel
// runways, the one on its side of the airport), and when it lands there. Only a light
// aircraft is thought to use a crosswind runway: others land on the runways parallel to the
// longest one in use. The time: to a point
// FINAL_NM out on the extended centreline at its ground speed (slowing as it comes in), then
// down the final at an approach speed.
const FINAL_NM = 10, FINAL_KT = 140;
function predictLanding(a, ap, rwys, t) {
    if (!a || !ap || a.ex == null || a.ey == null || !(a.gs > 60) || !rwys || !rwys.length) return null;
    const cl = Math.cos(ap.lat * Math.PI / 180);
    const ends = [];
    for (const r of ap.rw) for (const [name, i, j] of [[r[0], 2, 4], [r[1], 4, 2]]) {
        if (!rwys.includes(name) || r[i] == null || r[j] == null) continue;
        ends.push([name, r[i], r[i + 1], r[j], r[j + 1], r[6] || 0]);
    }
    const hdg = (e) => Math.atan2((e[4] - e[2]) * cl, e[3] - e[1]) * 180 / Math.PI;
    let use = ends;
    if (ends.length > 1 && !/^A1$/.test(a.cat || '')) {
        const main = ends.reduce((x, y) => (y[5] > x[5] ? y : x));
        use = ends.filter((e) => Math.abs(((hdg(e) - hdg(main)) % 360 + 540) % 360 - 180) < 25);
    }
    let best = null;
    for (const [name, la1, lo1, la2, lo2] of use) {
        const x1 = (lo1 - ap.lon) * 60 * cl, y1 = (la1 - ap.lat) * 60, x2 = (lo2 - ap.lon) * 60 * cl, y2 = (la2 - ap.lat) * 60;
        const len = Math.hypot(x2 - x1, y2 - y1); if (len < 0.05) continue;
        const ux = (x2 - x1) / len, uy = (y2 - y1) / len;          // the landing direction
        const fx = x1 - ux * FINAL_NM, fy = y1 - uy * FINAL_NM;    // the start of the final
        const toThr = Math.hypot(a.ex - x1, a.ey - y1);
        // already on the final's line, or nearly: straight to the threshold
        const along = (x1 - a.ex) * ux + (y1 - a.ey) * uy, off = Math.abs((a.ex - x1) * uy - (a.ey - y1) * ux);
        const onLine = along > 0 && along <= FINAL_NM + 2 && off < 1.5;
        const toFix = onLine ? 0 : Math.hypot(a.ex - fx, a.ey - fy);
        const score = onLine ? along : toFix + FINAL_NM;
        if (!best || score < best.score) best = { rwy: name, score, toFix, fin: onLine ? along : FINAL_NM, toThr };
    }
    if (!best) return null;
    const v1 = best.toFix > 40 ? a.gs : (a.gs + 210) / 2;   // slowing from the descent to the approach
    const sec = best.toFix / Math.max(120, v1) * 3600 + best.fin / Math.min(Math.max(a.gs, 110), FINAL_KT) * 3600;
    return { rwy: best.rwy, t: t + sec, nm: best.toFix + best.fin };
}

// runways in use: TFMS's configuration first, then the ATIS, then what was seen in the last 30 minutes
function runwaysInUse(ap, atis, t) {
    const out = { arr: new Set(), dep: new Set(), closed: new Set(), src: '' };
    const row = ((st.FL && st.FL.airports) || []).find((a) => sameAp(a[0], st.id));
    const cfg = row && row[5] ? row[5] : '';
    const m1 = /Arr ([\w/]+)/.exec(cfg), m2 = /Dep ([\w/]+)/.exec(cfg);
    if (m1) m1[1].split('/').forEach((r) => out.arr.add(r));
    if (m2) m2[1].split('/').forEach((r) => out.dep.add(r));
    if (out.arr.size || out.dep.size) out.src = 'FAA (TFMS)';
    if (atis) {
        if (!out.arr.size) atis.w.arr.forEach((r) => out.arr.add(r));
        if (!out.dep.size) atis.w.dep.forEach((r) => out.dep.add(r));
        atis.w.closed.forEach((r) => out.closed.add(r));
        if (!out.src && (out.arr.size || out.dep.size)) out.src = 'ATIS';
    }
    if (!out.arr.size && !out.dep.size && st.B) {
        for (const e of st.B.ev || []) if (t - e[5] < 1800 && e[4]) (e[0] === 1 ? out.arr : e[0] === 2 ? out.dep : new Set()).add(e[4].split('/')[0]);
        if (out.arr.size || out.dep.size) out.src = 'seen in the last 30 min';
    }
    return out;
}

function renderRunways(ap, atis, t) {
    const svg = $('#rwysvg'), info = $('#rwyinfo');
    if (!ap || !ap.rw.length) { svg.innerHTML = ''; info.innerHTML = `<p class="muted">${ap ? 'No runways known' : 'Loading&hellip;'}</p>`; return; }
    const use = runwaysInUse(ap, atis, t);
    const cl = Math.cos(ap.lat * Math.PI / 180);
    const pts = ap.rw.map((r) => [(r[3] - ap.lon) * 60 * cl, -(r[2] - ap.lat) * 60, (r[5] - ap.lon) * 60 * cl, -(r[4] - ap.lat) * 60]);
    let x0 = Infinity, y0 = Infinity, x1 = -Infinity, y1 = -Infinity;
    for (const p of pts) { x0 = Math.min(x0, p[0], p[2]); x1 = Math.max(x1, p[0], p[2]); y0 = Math.min(y0, p[1], p[3]); y1 = Math.max(y1, p[1], p[3]); }
    const span = Math.max(x1 - x0, y1 - y0, 0.3), s = 150 / span, cx = (x0 + x1) / 2, cy = (y0 + y1) / 2;
    const P = (x, y) => [100 + (x - cx) * s, 100 + (y - cy) * s];
    let h = '<rect x="0" y="0" width="200" height="200" rx="10" fill="#0b0f18"/>';
    const endIn = (n, set) => set.has(n) || set.has(n.replace(/^0/, ''));
    ap.rw.forEach((r, i) => {
        const [a, b] = [P(pts[i][0], pts[i][1]), P(pts[i][2], pts[i][3])];
        const closed = endIn(r[0], use.closed) || endIn(r[1], use.closed);
        const isA = endIn(r[0], use.arr) || endIn(r[1], use.arr), isD = endIn(r[0], use.dep) || endIn(r[1], use.dep);
        const col = closed ? '#7a2b2b' : isA && isD ? '#d6c24e' : isA ? '#38d27a' : isD ? '#4ea4ff' : '#5c6578';
        const wpx = Math.max(3, Math.min(9, (r[7] || 100) / 6076 * s * 2.2));
        h += `<line x1="${a[0].toFixed(1)}" y1="${a[1].toFixed(1)}" x2="${b[0].toFixed(1)}" y2="${b[1].toFixed(1)}" stroke="${col}" stroke-width="${wpx.toFixed(1)}" stroke-linecap="butt"/>`;
        if (closed) h += `<line x1="${a[0]}" y1="${a[1]}" x2="${b[0]}" y2="${b[1]}" stroke="#ff5d5d" stroke-width="1.2" stroke-dasharray="4 4"/>`;
        const lab = (p, q, name) => {   // the name just outside the end, and an arrow at ends in use
            const dx = p[0] - q[0], dy = p[1] - q[1], l = Math.hypot(dx, dy) || 1, ox = p[0] + dx / l * 11, oy = p[1] + dy / l * 11;
            const act = endIn(name, use.arr) || endIn(name, use.dep);
            h += `<text x="${ox.toFixed(1)}" y="${(oy + 3.5).toFixed(1)}" text-anchor="middle" font-size="10" font-family="monospace" font-weight="700" fill="${act ? '#fff' : '#8892a6'}">${esc(name)}</text>`;
            if (act) {   // the direction aircraft move along it: from this end towards the other
                const mx = p[0] - dx / l * 18, my = p[1] - dy / l * 18, ux = -dx / l, uy = -dy / l;
                h += `<path d="M${(mx + ux * 6).toFixed(1)},${(my + uy * 6).toFixed(1)} L${(mx - uy * 4).toFixed(1)},${(my + ux * 4).toFixed(1)} L${(mx + uy * 4).toFixed(1)},${(my - ux * 4).toFixed(1)}Z" fill="#fff" opacity=".85"/>`;
            }
        };
        lab(a, b, r[0]); lab(b, a, r[1]);
    });
    // the wind, from the ATIS: an arrow blowing from its direction
    const w = atis && atis.w.wind;
    h += '<text x="6" y="194" font-size="10" fill="#8892a6" font-family="monospace">N&#8593;</text>';
    svg.innerHTML = h;
    let windSvg = '';
    if (w && w.dir != null && w.spd > 0) {   // an arrow blowing from the wind's direction
        const r = (w.dir - 180) * Math.PI / 180, ux = Math.sin(r), uy = -Math.cos(r), bx = 20, by = 20;
        windSvg = `<svg width="40" height="40" viewBox="0 0 40 40" style="vertical-align:middle"><circle cx="20" cy="20" r="18" fill="#121826" stroke="#253047"/>`
            + `<line x1="${(bx - ux * 13).toFixed(1)}" y1="${(by - uy * 13).toFixed(1)}" x2="${(bx + ux * 8).toFixed(1)}" y2="${(by + uy * 8).toFixed(1)}" stroke="#ffc94a" stroke-width="2.4"/>`
            + `<path d="M${(bx + ux * 14).toFixed(1)},${(by + uy * 14).toFixed(1)} L${(bx + ux * 6 - uy * 5).toFixed(1)},${(by + uy * 6 + ux * 5).toFixed(1)} L${(bx + ux * 6 + uy * 5).toFixed(1)},${(by + uy * 6 - ux * 5).toFixed(1)}Z" fill="#ffc94a"/></svg>`;
    }
    // headwind and crosswind on the runways in use
    const comp = (name) => {
        if (!w || w.dir == null) return '';
        const hd = (parseInt(name, 10) || 0) * 10, d = (w.dir - hd) * Math.PI / 180;
        const head = Math.round(w.spd * Math.cos(d)), cross = Math.round(w.spd * Math.sin(d));
        return `${head >= 0 ? 'headwind' : 'tailwind'} ${Math.abs(head)} kt · crosswind ${Math.abs(cross)} kt${cross ? (cross > 0 ? ' from R' : ' from L') : ''}`;
    };
    const list = (set) => [...set].map((n) => `<div><span class="use ${set === use.arr ? 'a' : 'd'}">${esc(n)}</span> <span class="comp">${comp(n)}</span></div>`).join('');
    info.innerHTML = (windSvg ? `<div class="windrow">${windSvg}<span>wind ${pad3(w.dir)}° ${w.spd}${w.gust ? 'G' + w.gust : ''} kt</span></div>` : '')
        + (use.arr.size ? `<div class="muted">Landing</div>${list(use.arr)}` : '')
        + (use.dep.size ? `<div class="muted" style="margin-top:4px">Departing</div>${list(use.dep)}` : '')
        + (!use.arr.size && !use.dep.size ? '<p class="muted">Runways in use not known yet</p>' : '')
        + (use.closed.size ? `<div class="closed">Closed: ${esc([...use.closed].join(', '))}</div>` : '')
        + (use.src ? `<small>from ${esc(use.src)}</small>` : '');
}

function renderStatus(ap) {
    const box = $('#status');
    const ds = ((st.FAA && st.FAA.delays) || []).filter((d) => sameAp(d[0], st.id));
    const seen = new Set(), chips = [];
    for (const d of ds) { const k = d[1] + d[2]; if (seen.has(k)) continue; seen.add(k); chips.push(`<span class="chip ${esc(d[1])}">${esc(d[2])}</span>`); }
    const row = ((st.FL && st.FL.airports) || []).find((a) => sameAp(a[0], st.id));
    let h = '';
    if (row && row[5]) h += `<div class="cfg" title="FAA TFMS airport configuration">${esc(row[5])}</div>`;
    h += chips.length ? chips.join('') : (st.FAA ? '<span class="chip ok">No FAA delays reported</span>' : `<p class="muted">${st.rep ? 'FAA delays were not kept for this time' : 'FAA airport status not available'}</p>`);
    if (row && row[4]) h += `<p class="rvr">Runway visual range: ${esc(row[4])} ft</p>`;
    const edct = ((st.FL && st.FL.flights) || []).filter((f) => sameAp(f[3], st.id) && f[12] > now() - 300).length;
    if (edct) h += `<p><span class="chip D">${edct} flight${edct === 1 ? '' : 's'} with an EDCT</span></p>`;
    h += trafficManagement(ap);
    if (box._html !== h) {   // rewritten only on a change, with any advisory the reader opened kept open
        const open = new Set([...box.querySelectorAll('details[open] summary')].map((x) => x.textContent));
        box.innerHTML = h; box._html = h;
        for (const x of box.querySelectorAll('details summary')) if (open.has(x.textContent)) x.parentNode.open = true;
    }
}

// what the FAA's traffic managers have in place for this airport: metering (TBFM), the tower's
// configuration and restrictions (TFDM), ground stops, delay programs, restrictions, reroutes,
// advisories and deicing (TFMS), from metering.json and nas.json
function trafficManagement(ap) {
    const id = st.id, t = now(), N = st.NAS, items = [];
    if (!id || (!N && !st.MT)) return '';
    const codes = id.length === 4 && id[0] === 'K' ? [id, id.slice(1)] : [id];
    const names = (s) => codes.some((c) => new RegExp(`(^|[^A-Z0-9])${c}([^A-Z0-9]|$)`).test(s || ''));
    const until = (x) => (x ? `until ${hhmm(x)}` : '');
    const add = (cls, label, text, title) => items.push(`<li class="k-${cls}"${title ? ` title="${esc(title)}"` : ''}><b>${esc(label)}</b> ${esc(text)}</li>`);
    // TBFM: is arrival metering on, and how many flights it has delayed
    const mta = st.MT && Object.entries(st.MT.airports || {}).find(([k]) => sameAp(k, id));
    const mfl = ((st.MT && st.MT.flights) || []).filter((m) => sameAp(m[2], id) && (m[9] || m[7]) > t);
    if (mta && mta[1].metering.length) {
        const late = mfl.filter((m) => m[11] >= 60), worst = Math.max(0, ...late.map((m) => m[11]));
        add('meter', 'Arrival metering', `by ${mta[1].metering.join(', ')}${mfl.length ? ` · ${mfl.length} flights scheduled` : ''}${late.length ? ` · ${late.length} delayed, up to ${Math.round(worst / 60)} min` : ''}`,
            mta[1].cfg ? `TBFM configuration ${mta[1].cfg}` : '');
    } else if (mfl.length) add('meter', 'TBFM', `${mfl.length} arrivals scheduled, metering off`);
    if (mta && mta[1].aar) add('meter', 'TBFM arrival rate', `${mta[1].aar} an hour`);
    // TFDM: the tower's configuration, rates, demand, gridlock, closures
    const tda = N && N.tfdm && Object.entries(N.tfdm.airports || {}).find(([k]) => sameAp(k, id));
    if (tda) {
        const a = tda[1];
        if (a.cfg || a.aar || a.adr) add('cfg', 'Tower configuration', [a.cfg ? `${a.cfg}${a.cfg_t ? ' since ' + hhmm(a.cfg_t) : ''}` : '', a.aar ? `arrivals ${a.aar}/h` : '', a.adr ? `departures ${a.adr}/h` : ''].filter(Boolean).join(' · '),
            Object.entries(a.arr_rwy || {}).map(([r, v]) => `arrivals ${r} ${v}/h`).concat(Object.entries(a.dep_rwy || {}).map(([r, v]) => `departures ${r} ${v}/h`)).join(', '));
        const next = (a.demand || []).filter((d) => d[0] < t + 3600 && d[1] > t);
        if (next.length) add('cfg', 'Demand next hour', `${next.reduce((n, d) => n + d[2], 0)} arrivals · ${next.reduce((n, d) => n + d[3], 0)} departures`);
        if (a.gridlock && a.gridlock !== 'NO_PREDICTED_GRIDLOCK') add('bad', 'Gridlock', a.gridlock.toLowerCase().replace(/_/g, ' '));
        for (const c of a.closures || []) add('bad', `Closed ${c[4] || ''}`.trim(), `${(c[5] || []).join(', ').replace(/_/g, ' ') || c[0]}${c[3] ? ' ' + until(c[3]) : ''}`);
    }
    if (!N) return items.length ? `<ul class="tmi">${items.join('')}</ul>` : '';
    // ground stops and delay programs at this airport, with their numbers
    for (const p of (N.flow && N.flow.programs) || []) {
        if (!names(p.element)) continue;
        const what = { GS: 'Ground stop', GDP: 'Delay program', AFP: 'Airspace flow program' }[p.kind] || p.kind;
        add('bad', `${what}${p.state && p.state !== 'ACTUAL' ? ' (' + p.state.toLowerCase() + ')' : ''}`,
            [until(p.end), p.affected != null ? `${p.affected} flights held` : '', p.delay_avg != null ? `average ${Math.round(p.delay_avg)} min` : '', p.delay_max != null ? `longest ${Math.round(p.delay_max)} min` : ''].filter(Boolean).join(' · '));
    }
    // the tower's restrictions: APREQs, miles in trail, programs elsewhere that hold its departures
    const tdr = N.tfdm && Object.entries(N.tfdm.restrictions || {}).find(([k]) => sameAp(k, id));
    // (alike ones together: a tower can have a few dozen APREQs to one airport)
    const groups = new Map();
    for (const r of (tdr ? tdr[1] : [])) {
        const v = r.mit ? `${r.mit} miles in trail` : r.minit ? `${r.minit} min in trail` : '';
        const k = [r.type, r.element, v, r.restriction, r.type === 'GS' || r.type === 'GDP' ? r.name : ''].join('|');
        const g = groups.get(k) || { r, v, n: 0, names: new Set(), end: 0, ufn: false };
        g.n++; g.names.add(r.name); g.ufn = g.ufn || r.ufn; g.end = Math.max(g.end, r.end || 0);
        groups.set(k, g);
    }
    for (const { r, v, n, names: nm, end, ufn } of groups.values()) {
        const label = r.type === 'GS' ? 'Ground stop elsewhere' : r.type === 'GDP' ? 'Delay program elsewhere' : r.type === 'APREQ' ? 'Call for release' : r.type;
        const what = r.type === 'GS' || r.type === 'GDP' ? r.name : r.element ? `to ${r.element}` : r.name;
        add('warn', label, [what, n > 1 ? `${n} programs` : '', v, r.restriction.toLowerCase(), ufn ? 'until further notice' : until(end)].filter(Boolean).join(' · '),
            [[...nm].sort().join(', '), r.reason, r.by ? `requested by ${r.by}` : ''].filter(Boolean).join(' · '));
    }
    // restrictions TFMS has naming this airport
    for (const r of (N.flow && N.flow.restrictions) || []) {
        if (!names(r.airports) && !names(r.elements)) continue;
        if (r.start > t + 3 * 3600) continue;
        const v = r.cat === 'MIT' ? `${r.value} miles in trail` : r.cat === 'MINIT' ? `${r.value} min in trail` : r.cat;
        add('warn', v, `${r.type.toLowerCase()} ${r.elements}${r.airports && r.airports !== r.elements && r.airports !== 'ALL' ? ' to ' + r.airports : ''} · ${r.start > t ? 'from ' + hhmm(r.start) + ' ' : ''}${until(r.stop)}`,
            [r.reason, r.qualifier !== 'NONE' ? r.qualifier : '', `by ${r.facility}`, r.remarks].filter(Boolean).join(' · '));
    }
    for (const r of (N.flow && N.flow.reroutes) || []) {
        if (!(r.routes || []).some((x) => names(x[0]) || names(x[1])) && !names(r.name)) continue;
        add('warn', 'Reroute', `${r.name}${r.end ? ' · ' + until(r.end) : ''}`, [r.reason, r.traffic].filter(Boolean).join(' · '));
    }
    for (const [k, d] of Object.entries((N.flow && N.flow.deicing) || {})) {
        if (!names(k)) continue;
        add('cfg', 'Deicing', { 0: 'ended', 1: 'expected', 2: 'in progress' }[d[0]] || `status ${d[0]}`, d[2]);
    }
    for (const a of (N.flow && N.flow.advisories) || []) {
        if (!names(a.title) || t - a.sent > 6 * 3600) continue;
        items.push(`<li class="k-adv"><details><summary>${esc(hhmm(a.sent))} ${esc(a.title.replace(/^ATCSCC ADVZY /, 'Advisory '))}</summary><pre>${esc(a.text)}</pre></details></li>`);
    }
    const hb = Object.entries(N.holdbars || {}).find(([k]) => sameAp(k, id));
    if (hb) { const n = Object.values(hb[1]).reduce((x, l) => x + l.length, 0); add('cfg', 'Runway status lights', `${n} hold bar${n === 1 ? '' : 's'} lit`, 'Runway safety logic hold bars lit now (ASDE-X)'); }
    return items.length ? `<ul class="tmi">${items.join('')}</ul>` : '<p class="muted tmi-none">No traffic management in place</p>';
}

function renderTimeline(boards, t) {
    const svg = $('#timeline'), W = 600, H = 90, t0 = t - 2 * 3600, t1 = t + 3600;
    const X = (x) => ((x - t0) / (t1 - t0)) * W;
    let h = `<rect width="${W}" height="${H}" fill="#0b0f18" rx="6"/>`;
    for (let k = Math.ceil(t0 / 900) * 900; k <= t1; k += 900) {
        const x = X(k), hour = k % 3600 === 0;
        h += `<line x1="${x}" y1="10" x2="${x}" y2="${H - 14}" stroke="${hour ? '#2c3650' : '#1a2132'}"/>`;
        if (hour || k % 1800 === 0) h += `<text x="${x + 2}" y="${H - 3}" font-size="9" fill="#8892a6" font-family="monospace">${hhmm(k)}</text>`;
    }
    h += `<line x1="0" y1="45" x2="${W}" y2="45" stroke="#2c3650"/><line x1="${X(t)}" y1="4" x2="${X(t)}" y2="${H - 12}" stroke="#ffc94a" stroke-width="1.5"/><text x="${X(t) + 3}" y="12" font-size="9" fill="#ffc94a" font-family="monospace">${st.rep ? hhmm(t) : 'now'}</text>`;
    h += '<text x="4" y="20" font-size="9" fill="#4ea4ff" font-family="monospace">DEP</text><text x="4" y="80" font-size="9" fill="#38d27a" font-family="monospace">ARR</text>';
    const mark = (x, up, cls, title, hollow) => {
        const col = { d: '#4ea4ff', a: '#38d27a', g: '#ff5ce1' }[cls], y = up ? 30 : 60;
        h += `<g><title>${esc(title)}</title><rect x="${(x - 2).toFixed(1)}" y="${up ? y - 10 : y}" width="4" height="10" rx="1" fill="${hollow ? 'none' : col}" stroke="${col}" stroke-width="${hollow ? 1 : 0}"/></g>`;
    };
    for (const r of boards.allDeps) { const w = r.act || r.when; if (w >= t0 && w <= t1) mark(X(w), 1, 'd', `${r.cs} ${r.status.text}`, !r.act); }
    for (const r of boards.allArrs) { const w = r.act || r.when; if (w >= t0 && w <= t1) mark(X(w), 0, r.ga && !r.act ? 'g' : 'a', `${r.cs} ${r.status.text}`, !r.act); }
    for (const e of (st.B && st.B.ev) || []) if (e[0] === 3 && e[5] >= t0 && e[5] <= t) h += `<g><title>${esc(e[1])} go-around ${esc(e[4])}</title><circle cx="${X(e[5]).toFixed(1)}" cy="45" r="4" fill="#ff5ce1"/></g>`;
    svg.innerHTML = h;
    $('#tl-legend').textContent = st.rep ? 'filled: happened · outline: still to come · click to go there' : 'filled: happened · outline: expected';
}

// TBFM's arrival sequence: each runway's arrivals at their scheduled landing time (STA), a line back to
// TBFM's estimate (ETA) when they differ, coloured by the delay TBFM gives them; landed flights leave it
const SEQ_BEFORE = 300, SEQ_AFTER = 40 * 60;
function seqColour(d) { return d == null ? '#8892a6' : d < 60 ? '#38d27a' : d < 300 ? '#ffc94a' : '#ff6b5c'; }
function sequence(boards, t) {
    const lanes = new Map();
    for (const r of boards.arrs) {
        const m = r.mt;
        if (!m || r.act || !m.rwy) continue;
        const sta = m.staR || 0, eta = m.etaR || 0, at = sta || eta;
        if (!at || at < t - SEQ_BEFORE || at > t + SEQ_AFTER) continue;
        if (!lanes.has(m.rwy)) lanes.set(m.rwy, []);
        lanes.get(m.rwy).push({ r, sta, eta, at, delay: m.delay });
    }
    for (const l of lanes.values()) l.sort((a, b) => a.at - b.at);
    return [...lanes].sort((a, b) => a[0].localeCompare(b[0]));
}
function renderSequence(boards, t) {
    const card = $('#seq-card'), lanes = sequence(boards, t);
    card.hidden = !lanes.length;
    if (!lanes.length) { $('#seq').innerHTML = ''; return; }
    const W = Math.max(300, Math.round($('#seq').clientWidth || 400)), x0 = 8, x1 = W - 8,   // drawn at the card's width, in pixels
    X = (s) => x0 + (s - (t - SEQ_BEFORE)) / (SEQ_BEFORE + SEQ_AFTER) * (x1 - x0);
    let n = 0, late = 0;
    const html = lanes.map(([rwy, list]) => {
        let svg = `<line x1="${x0}" y1="40" x2="${x1}" y2="40" stroke="#2c3650" stroke-width="2"/>`;
        for (let m = 0; m <= SEQ_AFTER / 60; m += 10) {
            const x = X(t + m * 60);
            svg += `<line x1="${x}" y1="36" x2="${x}" y2="44" stroke="#4a5674"/><text x="${x}" y="58" font-size="10" text-anchor="middle" fill="#8892a6" font-family="monospace">${m ? `+${m}` : 'now'}</text>`;
        }
        list.forEach((f, i) => {
            const x = X(f.at), c = seqColour(f.delay), sel = st.sel && (st.sel === f.r.hex || st.selKey === f.r.cs);
            const tip = `${f.r.cs} ${f.r.type || ''} runway ${rwy}: scheduled ${hhmm(f.sta) || '-'}, estimated ${hhmm(f.eta) || '-'}`
                + `${f.delay != null && f.delay >= 60 ? `, ${Math.round(f.delay / 60)} min delay` : ''}${f.r.mt.fix ? ` · meter fix ${f.r.mt.fix}` : ''}`;
            let g = '';
            if (f.sta && f.eta && Math.abs(f.sta - f.eta) >= 30) g += `<line x1="${X(f.eta).toFixed(1)}" y1="40" x2="${x.toFixed(1)}" y2="40" stroke="${c}" stroke-width="3" opacity=".55"/>`;
            g += `<circle cx="${x.toFixed(1)}" cy="40" r="${sel ? 6 : 4.5}" fill="${c}" stroke="${sel ? '#fff' : '#0b0f18'}" stroke-width="1.5"/>`;
            g += `<text x="${x.toFixed(1)}" y="${[12, 22, 32][i % 3]}" font-size="10" text-anchor="middle" fill="#e8ecf4" font-family="monospace" font-weight="700">${esc(f.r.cs)}</text>`;
            svg += `<g data-hex="${esc(f.r.hex || '')}" data-key="${esc(f.r.cs)}" style="cursor:pointer"><title>${esc(tip)}</title>${g}</g>`;
            n++; if (f.delay != null && f.delay >= 300) late++;
        });
        const next = list.find((f) => f.at >= t - 60);
        return `<div class="lane"><div class="lane-h"><span>Runway ${esc(rwy)}</span><span class="muted">${list.length} in the next ${SEQ_AFTER / 60} min${next ? ` · next ${esc(next.r.cs)} ${esc(hhmm(next.at))}` : ''}</span></div><svg viewBox="0 0 ${W} 62">${svg}</svg></div>`;
    }).join('');
    if ($('#seq')._html !== html) { $('#seq').innerHTML = html; $('#seq')._html = html; }
    $('#seq-note').textContent = `TBFM · ${n} scheduled${late ? ` · ${late} delayed 5+ min` : ''}`;
}

function renderFinals(ap, boards) {
    const box = $('#finals'), fins = (st.B && st.B.fin) || [];
    if (!fins.length) { box.innerHTML = '<p class="muted">Nobody lined up on a runway within 20 nm</p>'; return; }
    box.innerHTML = fins.map(([rwy, list]) => {
        let svg = '<line x1="14" y1="30" x2="390" y2="30" stroke="#2c3650" stroke-width="2"/><rect x="2" y="24" width="12" height="12" fill="#38d27a" rx="2"/>';
        for (let m = 0; m <= 20; m += 5) { const x = 14 + m / 20 * 376; svg += `<line x1="${x}" y1="26" x2="${x}" y2="34" stroke="#4a5674"/><text x="${x}" y="50" font-size="10" text-anchor="middle" fill="#8892a6" font-family="monospace">${m}${m === 20 ? 'nm' : ''}</text>`; }
        list.forEach(([hex, d], i) => {
            const a = liveByHex(hex), x = 14 + Math.min(d, 20) / 20 * 376, nm = a ? a.flight || a.hex : hex, sel = st.sel === hex;
            svg += `<g data-hex="${esc(hex)}"><path d="M${x - 6},30 L${x + 5},24 L${x + 5},36Z" fill="${sel ? '#4ea4ff' : '#4fe0e8'}"/><text x="${x}" y="${i % 2 ? 14 : 20}" font-size="10" text-anchor="middle" fill="#e8ecf4" font-family="monospace" font-weight="700">${esc(nm)}</text></g>`;
        });
        const rows = list.map(([hex, d, gs], i) => {
            const a = liveByHex(hex), sec = gs > 40 ? d / gs * 3600 : 0;
            return `<tr data-hex="${esc(hex)}"${st.sel === hex ? ' class="sel"' : ''}><td class="fl">${esc(a ? a.flight || a.hex : hex)}</td><td>${esc(a ? a.type : '')}</td><td>${d.toFixed(1)} nm</td><td>${sec ? mmss(sec) : ''}</td><td>${i ? `gap ${(d - list[i - 1][1]).toFixed(1)}` : ''}</td><td>${a ? esc(fmtAlt(a.alt)) : ''}</td></tr>`;
        }).join('');
        return `<div class="lane"><div class="lane-h"><span>Runway ${esc(rwy)}</span><span class="muted">${list.length} on final</span></div><svg viewBox="0 0 400 56">${svg}</svg><table>${rows}</table></div>`;
    }).join('');
}

function ago(sec) {
    const m = Math.max(0, Math.round(sec / 60));
    return m < 60 ? `${m} min ago` : `${Math.floor(m / 60)} h ${pad(m % 60)} min ago`;
}
// TBFM's metering of an arrival, in a few words: "BRDJE +3 min", or on time
function meterNote(r) {
    const m = r.mt;
    if (!m || r.act || !m.fix || (!m.sta && !m.staR)) return '';
    const d = m.delay;
    return `meter ${m.fix}${d == null ? '' : d >= 60 ? ` +${Math.round(d / 60)} min` : ' on time'}${/F/.test(m.flags) ? ' · frozen' : ''}`;
}
const TD_STATE = { SCHEDULED: 'Scheduled', AT_STAND: 'At the gate', RAMP_TAXI_OUT: 'Taxiing out (ramp)', AMA_TAXI_OUT: 'Taxiing out',
    RAMP_TAXI_IN: 'Taxiing in (ramp)', AMA_TAXI_IN: 'Taxiing in', EN_ROUTE: 'En route', IN_QUEUE: 'In the departure queue' };
const tdState = (s) => TD_STATE[s] || (s ? s.charAt(0) + s.slice(1).toLowerCase().replace(/_/g, ' ') : '');
const minutes = (sec) => (sec == null ? '' : sec < 90 ? `${Math.round(sec)} s` : `${Math.round(sec / 60)} min`);

function renderGround(ap, boards) {
    const box = $('#ground');
    if (!ap) { box.innerHTML = ''; return; }
    const t = now();
    const g = LIVE.filter((a) => onGround(a, ap)).map((a) => ({ a, s: surface(a, ap) }));
    const parked = boards.parked || [];
    $('#gnd-count').textContent = g.length || parked.length ? `${g.length}${parked.length ? ` seen · ${parked.length} not seen` : ''}` : '';
    if (!g.length && !parked.length) {
        box.innerHTML = `<p class="muted">No aircraft seen on the ground here${ap.dist != null && ap.dist > 25 ? ` (${Math.round(ap.dist)} nm from the receiver: aircraft on the ground are often below its horizon)` : ''}</p>`;
        return;
    }
    const order = { rwy: 0, cross: 1, taxi: 2, parked: 3 };
    g.sort((x, y) => order[x.s.kind] - order[y.s.kind] || (y.a.gs || 0) - (x.a.gs || 0));
    const dep = new Map(boards.deps.map((r) => [r.hex || (r.live && r.live.hex), r])), arr = new Map(boards.arrs.map((r) => [r.hex || (r.live && r.live.hex), r]));
    const seen = g.map(({ a, s }) => {
        const d = dep.get(a.hex), r = arr.get(a.hex);
        const what = s.kind === 'rwy' ? `<span class="pill rwy">Runway ${esc(s.rwy)}</span>` : s.kind === 'cross' ? `<span class="pill taxi">Crossing ${esc(s.rwy)}</span>`
            : s.kind === 'taxi' ? `<span class="pill taxi">Taxiing</span>` : '<span class="pill done">Parked</span>';
        const plan = d && !d.act ? `to ${d.to || '?'}` : r && r.act ? `from ${r.from || '?'}` : a.route ? a.route : '';
        return `<tr data-hex="${esc(a.hex)}"${st.sel === a.hex ? ' class="sel"' : ''}><td class="fl">${esc(a.flight || a.reg || a.hex)}${a.src === 'FAA' ? '<span class="src" title="Seen by the FAA\'s surface radar, not by this receiver">FAA</span>' : ''}</td><td class="ac">${esc(a.type || '')}</td><td>${what}</td><td class="gs">${a.gs ? Math.round(a.gs) + ' kt' : ''}</td><td class="gs">${esc(plan)}</td></tr>`;
    });
    // landed and not seen leaving: probably still here
    const inferred = parked.slice(0, 30).map((r) => {
        const key = st.sel === (r.hex || `key:${r.cs}`);
        const next = r.hex ? boards.deps.find((d) => d.hex === r.hex && !d.act && d.cs !== r.cs) : null;   // the same aircraft's next flight
        return `<tr class="inferred${key ? ' sel' : ''}" data-hex="${esc(r.hex || '')}" data-key="${esc(r.cs)}" title="Landed ${esc(hhmm(r.act))}${r.rwy ? ' on ' + esc(r.rwy) : ''} and not seen leaving since: probably still on the ground">`
            + `<td class="fl">${esc(r.cs)}</td><td class="ac">${esc(r.type || '')}</td><td><span class="pill done">Landed ${ago(t - r.act)}</span></td>`
            + `<td class="gs">${esc(hhmm(r.act))}</td><td class="gs">${next ? `next ${esc(next.cs)}${next.to ? ' to ' + esc(next.to) : ''}${next.est ? ' ' + esc(hhmm(next.est)) : ''}${next.gate ? ' · gate ' + esc(next.gate) : ''}` : r.from ? `from ${esc(r.from)}` : ''}</td></tr>`;
    });
    box.innerHTML = `<table>${seen.join('')}${inferred.length ? `<tr class="gsub"><td colspan="5">Landed and not seen leaving: probably still here, not seen now</td></tr>${inferred.join('')}${parked.length > 30 ? `<tr class="inferred"><td colspan="5">and ${parked.length - 30} more, landed up to 12 hours ago</td></tr>` : ''}` : ''}</table>`;
}

function renderSelected(ap, boards, t) {
    const card = $('#sel-card');
    if (!st.sel) { card.hidden = true; return; }
    const hex = st.sel.startsWith('key:') ? '' : st.sel, key = st.sel.startsWith('key:') ? st.sel.slice(4) : '';
    const a = hex ? liveByHex(hex) : null;
    const same = (x) => (hex && (x.hex === hex || (x.live && x.live.hex === hex))) || (key && x.cs === key);
    const keyed = (x) => st.selKey && x.cs === st.selKey && same(x) || (st.selKey && !hex && x.cs === st.selKey);
    let d = boards.deps.find(keyed), r = [...boards.arrs, ...(boards.parked || [])].find(keyed);
    if (!d && !r) { d = boards.deps.find(same); r = [...boards.arrs, ...(boards.parked || [])].find(same); }
    const cs = (st.selKey && [d, r].some((x) => x && x.cs === st.selKey) ? st.selKey : '') || (a && a.flight) || (d && d.cs) || (r && r.cs) || hex;
    if (!cs) { card.hidden = true; return; }
    card.hidden = false;
    const al = airline(cs);
    const plan = ((st.FL && st.FL.flights) || []).find((f) => f[0] === cs);
    const rows = [];
    if (al && al.name) rows.push(['Airline', al.name]);
    if (a && a.reg) rows.push(['Registration', a.reg]);
    if (a && (a.typeLong || a.type)) rows.push(['Aircraft', `${a.type || ''}${a.typeLong ? ' · ' + a.typeLong : ''}`]);
    else if ((d || r) && (d || r).type) rows.push(['Aircraft', (d || r).type]);
    if (plan) rows.push(['FAA flight plan', `${plan[3] || '?'} → ${plan[4] || '?'}${plan[11] ? ` (diverted from ${plan[11]})` : ''}`]);
    else if (a && a.route) rows.push(['Route', a.route]);
    if (plan && plan[5]) rows.push([plan[6] ? 'Departed' : 'Departs (est.)', hhmm(plan[5])]);
    if (plan && plan[7]) rows.push([plan[8] === 1 ? 'Arrived' : 'Arrives (est.)', hhmm(plan[7])]);
    if (plan && plan[12]) rows.push(['EDCT', hhmm(plan[12])]);
    if (d && d.gate) rows.push(['Gate', d.gate]);
    if (d && d.sid) rows.push(['Departure procedure', d.sid]);
    if (a) {
        if (a.alt != null) rows.push(['Altitude', `${fmtAlt(a.alt)}${a.rate ? ` · ${a.rate > 0 ? '+' : ''}${Math.round(a.rate)} ft/min` : ''}`]);
        if (a.gs != null) rows.push(['Speed / track', `${Math.round(a.gs)} kt${a.track != null ? ' · ' + Math.round(a.track) + '°' : ''}`]);
        if (a.dist != null && ap) rows.push([`From ${ap.id}`, `${a.dist.toFixed(1)} nm ${compass(Math.atan2(a.ex, a.ey) * 180 / Math.PI)}`]);
        if (a.squawk) rows.push(['Squawk', a.squawk + (a.emerg ? ' EMERGENCY' : '')]);
        if (a.src === 'FAA') rows.push(['Seen by', `the FAA's surface radar${/^faa-/.test(a.hex) ? '' : ` · ${a.hex}`}${a.seen > 5 ? ` · ${Math.round(a.seen)} s ago` : ''}`]);
        else rows.push(['Address', `${a.hex}${a.src ? ' · ' + a.src : ''}${a.seen > 5 ? ` · seen ${Math.round(a.seen)} s ago` : ''}`]);
    }
    const m = (r && r.mt) || (d && d.mt);
    if (m && (m.sta || m.staR || m.eta || m.etaR)) {
        rows.push([d && !r ? `Metering at ${d.to || 'arrival'} (TBFM)` : 'Metering (TBFM)', [m.fix ? `${m.fix}${m.sta ? ' ' + hhmm(m.sta) : m.eta ? ' est. ' + hhmm(m.eta) : ''}` : '',
            m.delay != null ? (m.delay >= 60 ? `${Math.round(m.delay / 60)} min delay` : 'no delay') : '', /F/.test(m.flags) ? 'frozen' : '', /S/.test(m.flags) ? 'suspended' : ''].filter(Boolean).join(' · ')]);
        if (m.staR || m.etaR) rows.push(['Runway (TBFM)', `${m.rwy || '?'} · ${m.staR ? 'scheduled ' + hhmm(m.staR) : ''}${m.etaR ? (m.staR ? ', ' : '') + 'estimated ' + hhmm(m.etaR) : ''}`]);
        if (m.gate && r && !d) rows.push(['Arrival gate (TBFM)', m.gate.replace(/_/g, ' ').toLowerCase()]);
    }
    const td = (d && d.td) || (r && r.td);
    if (td) {
        rows.push(['Tower (TFDM)', [tdState(td.state), td.rwy ? `runway ${td.rwy}` : '', td.fix ? (d ? 'via ' : 'from ') + td.fix : ''].filter(Boolean).join(' · ')]);
        if (td.obt && d) rows.push(['Off the gate', hhmm(td.obt)]);
        if (td.rwyT) rows.push([d ? 'Takes off (TFDM)' : 'Lands (TFDM)', `${hhmm(td.rwyT)}${td.earliest && td.earliest !== td.rwyT ? ` · earliest ${hhmm(td.earliest)}` : ''}`]);
        if (td.taxi != null || td.queue) rows.push([d ? 'Taxi out' : 'Taxi in', [minutes(td.taxi), td.queue ? `${minutes(td.queue)} in the queue` : ''].filter(Boolean).join(' · ')]);
        if (td.delay) rows.push(['Delay (TFDM)', [minutes(td.delay), td.tmi, td.why].filter(Boolean).join(' · ')]);
    }
    const sl = (d && d.slot) || (r && r.slot);
    if (sl) rows.push([sl[6] === 'GS' ? 'Ground stop slot' : 'Program slot', `${sl[0]}: off ${hhmm(sl[4])}, arrives ${hhmm(sl[5])}`]);
    const fca = st.NAS && st.NAS.flow && st.NAS.flow.captured && st.NAS.flow.captured[cs];
    if (fca) rows.push(['Flow constrained areas', Object.entries(fca).map(([n, v]) => `${n}${v[0] ? ' ' + hhmm(v[0]) : ''}`).join(', ')]);
    const amd = st.NAS && st.NAS.flow && st.NAS.flow.amendments && st.NAS.flow.amendments[cs];
    if (amd) rows.push(['Reroute amendment', `${amd.status.toLowerCase()} · ${amd.route}`]);
    if (!a && !d && r && r.act && (boards.parked || []).includes(r)) rows.push(['On the ground', `probably: landed ${hhmm(r.act)}${r.rwy ? ' on ' + r.rwy : ''}, ${ago(now() - r.act)}, and not seen leaving`]);
    const s = (d && d.status) || (r && r.status);
    $('#sel').innerHTML = `<div class="big"><span class="fl">${al && al.name ? `<span class="al" style="background:${al.col}">${al.code}</span>` : ''}${esc(cs)}</span>${s ? `<span class="pill ${s.cls}">${esc(s.text)}</span>` : ''}</div>`
        + `<dl>${rows.map(([k, v]) => `<dt>${esc(k)}</dt><dd>${esc(v)}</dd>`).join('')}</dl>`
        + (a && a.src === 'FAA' ? '<p class="muted">Not received here: its position is from the FAA\'s surface radar</p>'
            : st.rep ? (a ? '' : '<p class="muted">Not received here at this time</p>')
            : a ? `<p><a href="./?icao=${encodeURIComponent(a.hex.replace('~', ''))}">Open on the map &rarr;</a></p>` : '<p class="muted">Not received here right now</p>');
}

function renderFoot() {
    if (st.rep) {
        $('#foot').innerHTML = `Replay: movements, ATIS, runway configuration and FAA delays from the flight log, aircraft from the receiver's history. Flights still to come are shown at the time they left or landed; plans, gates, clearances and metering are not kept. Times are ${st.utc ? 'UTC' : 'local to this browser'}. <a href="./">Map</a> · <a href="log.html">Flight log</a>`;
        return;
    }
    const FL = st.FL;
    const parts = ['Movements are worked out from the positions this receiver sees'];
    if (FL) parts.push(`FAA SWIM: ${(FL.feeds || []).join(', ') || 'not connected'} (updated ${hhmm(FL.t)})`);
    else parts.push(st.noFL ? 'no FAA SWIM data (extras service)' : 'loading the FAA data');
    if (LIVE.some((a) => a.src === 'FAA')) parts.push('aircraft in teal: the FAA\'s surface radar');
    if (st.FAA) parts.push('FAA airport status');
    if (st.MT && (st.MT.flights || []).length) parts.push('metering: TBFM');
    if (st.NAS && st.NAS.tfdm && (st.NAS.tfdm.flights || []).some((f) => sameAp(f[1], st.id))) parts.push('tower flight data: TFDM');
    $('#foot').innerHTML = `${esc(parts.join(' · '))}. Times are ${st.utc ? 'UTC' : 'local to this browser'}. <a href="./">Map</a> · <a href="log.html">Flight log</a> · <a href="classic.html">Classic map</a>`;
}

let renderQueued = false;
function render() {
    if (renderQueued) return;
    renderQueued = true;
    requestAnimationFrame(() => {
        renderQueued = false;
        const t = now(), ap = st.B && st.B.ap && st.B.ap.id === st.id ? st.B.ap : (st.B && st.B.ap) || null;
        LIVE = liveList();
        if (st.rep) { Object.assign(st, replayView(st.rep.data, t)); renderReplay(t); }
        const boards = buildBoards(ap);
        renderHeader(ap, boards, t);
        renderBoards(ap, boards, t);
        const atis = renderAtis(ap);
        renderRunways(ap, atis, t);
        renderStatus(ap);
        renderTimeline(boards, t);
        renderSequence(boards, t);
        renderFinals(ap, boards);
        renderGround(ap, boards);
        renderSelected(ap, boards, t);
        renderFoot();
        $('#tzbtn').textContent = st.utc ? 'UTC' : 'Local';
        $('#mapmsg').textContent = !st.X ? 'Starting the map…' : !ap && st.id ? `Finding ${st.id}…` : st.rep ? replayMapNote() : '';
    });
}

function clocks() {
    const d = st.rep ? new Date(st.rep.t * 1000) : new Date();
    $('#clock-local').textContent = `${pad(d.getHours())}:${pad(d.getMinutes())}`;
    $('#clock-utc').textContent = `${pad(d.getUTCHours())}${pad(d.getUTCMinutes())}Z`;
}

// ---- replay: the board at an earlier time ------------------------------------------------
// What the log answers (extras/log?view=board, flightlog.py) as this page's live data would have
// been at time t: the movements so far as events, those of the next hours as "later"
const REP_BACK = 12 * 3600, REP_AHEAD = 5 * 3600;   // what a moment needs: who landed and is still here; who is to come
function replayView(j, t) {
    if (!j) return { FL: null, FAA: null };
    const at = {};
    for (const [when, k, v] of j.info) if (when <= t && (!at[k] || when >= at[k][0])) at[k] = [when, v];
    const text = (k) => (at[k] ? at[k][1] : '');
    let atis = text('atis') ? JSON.parse(text('atis')) : ['', 0, ''];
    if (t - atis[1] > 3 * 3600) atis = ['', 0, ''];   // hourly: the service was not running
    const row = (r) => [j.ap, r[1], r[2], r[3], r[5], r[6], r[0], r[7], r[8], r[4]], FL = { t, flights: [], cleared: [], events: [], later: [], around: [] };
    for (const r of j.rows) {
        if (r[0] <= t - REP_BACK || r[0] > t + REP_AHEAD) continue;
        if (r[1] === 'G') { if (r[0] <= t) FL.around.push(row(r)); } else (r[0] <= t ? FL.events : FL.later).push(row(r));
    }
    FL.airports = atis[2] || text('rvr') || text('cfg') ? [[j.ap, ...atis, text('rvr'), text('cfg')]] : [];
    return { FL, FAA: j.since_info && j.since_info <= t ? { delays: (text('faa') ? JSON.parse(text('faa')) : []).map((d) => [j.ap, ...d]) } : null };
}
// the history chunks wanted at t, the nearest first. chunks: [[from, to, name], ...]
function chunksFor(chunks, t, ahead) {
    const off = (c) => (t < c[0] ? c[0] - t : t > c[1] ? t - c[1] : 0);
    return chunks.filter((c) => c[1] > t - 2700 && c[0] < t + ahead).sort((a, b) => off(a) - off(b));
}
// the history the server has: chunks_all goes back PTRACKS hours, chunks only what a map loads when it opens
const chunkNames = (j) => j.chunks_all || j.chunks || [];
// chunks.json's names with the time each covers: from the one before to when it was closed
function chunkTimes(names, tNow) {
    const done = names.map((n) => [/^chunk_(\d+)/.exec(n), n]).filter((x) => x[0]).map(([m, n]) => [+m[1] / 1000, n]).sort((a, b) => a[0] - b[0]);
    const out = done.map(([to, n], i) => [i && to - done[i - 1][0] < 3600 ? done[i - 1][0] : to - 600, to, n]);
    const last = done.length ? done[done.length - 1][0] : tNow - 600;
    for (const n of names) if (/^current/.test(n)) out.push([last, tNow, n]);   // the newest, still open
    return out;
}

async function replayLoad() {   // the log's answer around the time shown
    const R = st.rep, t = R.t, wall = Date.now() / 1000, d = R.data;
    if (R.busy || !st.id || wall < (R.retry || 0)) return;
    const from = Math.floor(t - REP_BACK - 3 * 3600), to = Math.ceil(t + REP_AHEAD + 5 * 3600);
    if (d && d.ask === st.id && d.from <= t - REP_BACK && d.to >= t + REP_AHEAD && !(d.got < t + REP_AHEAD + 120 && wall - d.got > 60)) return;
    R.busy = true;
    const id = st.id;
    try {
        const r = await fetch(`extras/log?view=board&ap=${id}&from=${from}&to=${to}`, { cache: 'no-store' });
        const j = r.ok ? await r.json() : null;
        if (!j) throw new Error(r.status === 404 ? 'no flight log on this server (the extras service)' : `the flight log did not answer (${r.status})`);
        j.ask = id; j.got = wall;
        if (id === st.id) { R.data = j; R.err = ''; }
    } catch (e) { R.err = e.message; R.retry = wall + 20; }
    R.busy = false;
    render();
    replayLoad();   // it may have moved on meanwhile
}
async function replayChunks() {   // the receiver's positions around the time shown, into the module
    const R = st.rep, X = st.X;
    if (!X || R.loading) return;
    R.loading = true;
    try {
        if (!R.chunks) {
            const r = await fetch('chunks/chunks.json', { cache: 'no-store' });
            R.chunks = r.ok ? chunkTimes(chunkNames(await r.json()), Date.now() / 1000) : [];
        }
        for (;;) {
            const need = chunksFor(R.chunks, R.t, 1200 + (R.play ? 20 * R.speed : 0));
            const next = need.find((c) => !R.have.has(c[2]));
            R.near = need.some((c) => c[0] <= R.t && c[1] >= R.t); R.wait = !!next && (R.t < next[1] + 60 && R.t > next[0] - 60);
            if (!next) break;
            const r = await fetch(`chunks/${next[2]}`, { cache: /^current/.test(next[2]) ? 'no-store' : 'default' });
            if (R.held > 600000) { X.replay_clear(); R.have.clear(); R.held = 0; }   // moved about a lot: begin again
            R.have.add(next[2]);
            if (!r.ok) continue;   // gone from the server by now
            const b = await r.arrayBuffer(), q = X.alloc(b.byteLength);
            if (!q) break;
            new Uint8Array(X.memory.buffer, q, b.byteLength).set(new Uint8Array(b));
            R.held = X.replay_feed(q, b.byteLength);
        }
    } catch (e) { console.warn('replay positions', e); }
    R.loading = false;
}
function replayTick(dt) {
    const R = st.rep;
    if (!R.play || !(dt > 0)) return;
    R.t += dt * R.speed;
    const end = Date.now() / 1000 - 5;
    if (R.t >= end) { R.t = end; R.play = false; }
}
function replaySeek(t) {
    const R = st.rep;
    if (!Number.isFinite(t)) return;
    R.t = Math.min(Date.now() / 1000 - 5, Math.max(t, 1e9));
    poll(); clocks(); replayStep();
    render();
}
function replayStep() {   // each second, and after a move: what the time shown needs, and the page's address
    const R = st.rep;
    replayLoad(); replayChunks();
    const s = Math.round(R.t), wall = Date.now();
    if (s !== R.shown && wall - (R.urlAt || 0) > (R.play ? 5000 : 900)) {
        R.shown = s; R.urlAt = wall;
        const q = new URLSearchParams(location.search); q.set('t', s);
        history.replaceState(null, '', `${location.pathname}?${q}`);
    }
}
function replayMapNote() {
    const R = st.rep, c = R.chunks;
    if (!c || R.wait) return 'Loading the aircraft…';
    if (R.near) return '';
    return c.length ? `No aircraft positions for this time: the receiver's history here begins ${dayTime(c[0][0])}` : 'No aircraft positions: this server keeps no history';
}
const dayTime = (t) => `${new Date(t * 1000).toLocaleDateString('en-GB', { day: 'numeric', month: 'short', timeZone: st.utc ? 'UTC' : undefined })} ${hhmm(t)}`;
// the start and length of the day t is in, as the page shows times
function dayOf(t, utc) {
    const d = new Date(t * 1000);
    const a = utc ? Date.UTC(d.getUTCFullYear(), d.getUTCMonth(), d.getUTCDate()) : new Date(d.getFullYear(), d.getMonth(), d.getDate()).getTime();
    const b = utc ? a + 86400000 : new Date(d.getFullYear(), d.getMonth(), d.getDate() + 1).getTime();
    return [a / 1000, (b - a) / 1000];
}
function localInput(t, utc) {   // for the date and time box: yyyy-mm-ddThh:mm
    const d = new Date(t * 1000);
    return (utc ? [d.getUTCFullYear(), d.getUTCMonth() + 1, d.getUTCDate()] : [d.getFullYear(), d.getMonth() + 1, d.getDate()]).map((x) => pad(x)).join('-')
        + 'T' + (utc ? [d.getUTCHours(), d.getUTCMinutes()] : [d.getHours(), d.getMinutes()]).map(pad).join(':');
}
function renderReplay(t) {
    const R = st.rep, box = $('#rep-at'), sl = $('#rep-day'), [a, len] = dayOf(t, st.utc);
    if (document.activeElement !== box) box.value = localInput(t, st.utc);
    sl.max = len - 1;
    if (!R.drag) sl.value = Math.floor(t - a);
    $('#rep-play').textContent = R.play ? '❚❚ Pause' : '▶ Play';
    const d = R.data, note = R.err ? `Only what the receiver saw: ${R.err}`
        : d && (!d.since || t < d.since) ? (d.since ? `The FAA's arrivals and departures were not logged before ${dayTime(d.since)}` : 'No arrivals and departures in the flight log yet')
            : d && (!d.since_info || t < d.since_info) ? `ATIS, runways and delays were not logged ${d.since_info ? `before ${dayTime(d.since_info)}` : 'yet'}` : '';
    if ($('#rep-note').textContent !== note) $('#rep-note').textContent = note;
}
function startReplay(t) {
    st.rep = { t: Math.min(t, Date.now() / 1000 - 5), play: false, speed: 60, data: null, err: '', chunks: null, have: new Set(), held: 0, near: true, wait: true };
    const R = st.rep;
    document.body.classList.add('replaying');
    $('#replay').hidden = false; $('#replink').hidden = true;
    $('#rep-play').onclick = () => { R.play = !R.play; render(); };
    $('#rep-speed').onchange = (e) => { R.speed = +e.target.value; };
    for (const b of document.querySelectorAll('#replay [data-step]')) b.onclick = () => replaySeek(R.t + +b.dataset.step);
    $('#rep-at').onchange = (e) => { const v = e.target.value; if (v) replaySeek(Date.parse(st.utc ? `${v}Z` : v) / 1000); };
    const sl = $('#rep-day');
    sl.oninput = () => { R.drag = true; replaySeek(dayOf(R.t, st.utc)[0] + +sl.value); };
    sl.onchange = () => { R.drag = false; render(); };
    $('#timeline').onclick = (e) => { const b = $('#timeline').getBoundingClientRect(); replaySeek(R.t - 7200 + (e.clientX - b.left) / b.width * 10800); };
    $('#timeline-card').title = 'Click to go to that time';
    setInterval(replayStep, 1000);
}

// ---- start -------------------------------------------------------------------------------
(() => {
    const q = new URLSearchParams(location.search);
    let id = (q.get('airport') || '').toUpperCase();
    if (!/^[A-Z0-9]{2,8}$/.test(id)) { try { id = localStorage.getItem('wasm1090-board-ap') || ''; } catch (e) { id = ''; } }
    if (/^\d{10}$/.test(q.get('t') || '')) startReplay(+q.get('t'));
    if (/^[A-Z0-9]{2,8}$/.test(id)) { st.id = id; links(id); }
    clocks(); setInterval(clocks, 1000);
    render();
    startMap().then(() => { setInterval(() => { if (!st.rep || !st.rep.play) poll(); }, 1000); if (st.rep) setInterval(() => { if (st.rep.play) poll(); }, 400); poll(); }, (e) => { console.error(e); $('#mapmsg').textContent = 'This browser could not start the WebAssembly map'; });
    if (st.rep) { replayStep(); return; }   // nothing of now
    pollFaa(); setInterval(pollFaa, 300000);
    pollNas(); setInterval(pollNas, 30000);
})();
