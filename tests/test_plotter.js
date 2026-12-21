#!/usr/bin/env node
// Checks html/plotter.wasm without a browser: it fetches what it should, parses
// synthetic aircraft.json/receiver.json, draws aircraft where they are, survives
// failed requests, and keeps memory flat across many updates. osmTest() feeds
// it hand-encoded OpenStreetMap vector tiles and checks they are decoded, drawn
// and labelled, and that the tile cache stays bounded while panning.
'use strict';
const assert = require('assert');
const fs = require('fs');
const path = require('path');

const html = path.join(__dirname, '..', 'html');
const W = 800, H = 600;
const RX = { lat: 36.168, lon: -97.065 };

function aircraftJson(n, t) {
    const list = [];
    for (let i = 0; i < n; i++) {
        list.push({
            hex: (0xa00000 + i).toString(16), type: 'adsb_icao', flight: 'TEST' + i + '  ',
            alt_baro: 1000 + i * 3000, gs: 250, track: (i * 37) % 360, baro_rate: 0, squawk: '1200', category: 'A3',
            lat: RX.lat + 0.1 * Math.sin(i + t), lon: RX.lon + 0.1 * Math.cos(i + t), seen_pos: 0.4, seen: 0.2,
            rssi: -20, messages: 100 + t, mlat: [], tisb: [],
        });
    }
    list.push({ hex: '~123456', type: 'tisb_other', alt_baro: 'ground', lat: RX.lat, lon: RX.lon + 0.3, seen_pos: 1, seen: 1, mlat: [], tisb: ['lat', 'lon'] });
    list.push({ hex: 'abcdef', type: 'mode_s', seen: 3, mlat: [], tisb: [] });   /* no position */
    return JSON.stringify({ now: 1700000000 + t, messages: 1000 * t, aircraft: list });
}

async function main() {
    let X;
    const requests = [];
    const queue = [];
    let tick = 0;
    const str = (p, n) => Buffer.from(new Uint8Array(X.memory.buffer, p, n)).toString('latin1');
    const env = {
        fetch(id, p, n) { requests.push(str(p, n)); queue.push([id, str(p, n)]); },
        log() {}, cursor() {}, page() {}, open(p, n) { requests.push('open:' + str(p, n)); }, post() {}, store() {},
    };
    const { instance } = await WebAssembly.instantiate(fs.readFileSync(path.join(html, 'plotter.wasm')), { env });
    X = instance.exports;
    const deliver = (id, body, status = 200) => {
        if (body == null) { X.fetched(id, 0, 0, status); return; }
        const b = Buffer.from(body);
        const q = X.alloc(b.length);
        new Uint8Array(X.memory.buffer, q, b.length).set(b);
        X.fetched(id, q, b.length, status);
    };
    const pump = () => {
        while (queue.length) {
            const [id, url] = queue.shift();
            if (url === 'basemap.bin') deliver(id, fs.readFileSync(path.join(html, 'basemap.bin')));
            else if (url === 'data/receiver.json') deliver(id, JSON.stringify({ refresh: 1000, lat: RX.lat, lon: RX.lon }));
            else if (url === 'data/aircraft.json') deliver(id, aircraftJson(12, tick));
            else deliver(id, null, 404);   /* aircraft database is not available here */
        }
    };
    const cfg = Buffer.from('basemap=basemap.bin\ndb=db-test\nclassic=classic.html\n');
    new Uint8Array(X.memory.buffer, X.config_buf(), cfg.length).set(cfg);
    X.init(cfg.length);
    X.resize(W, H, 1);
    let t = 1000;
    const step = (n = 1) => { for (let i = 0; i < n; i++) { t += 1100; tick++; X.frame(t); pump(); X.frame(t + 1); } };
    step(3);

    // the fetches it asks for
    assert.ok(requests.includes('basemap.bin'));
    assert.ok(requests.includes('data/receiver.json'));
    assert.ok(requests.includes('data/aircraft.json'));
    assert.ok(requests.includes('db-test/icao_aircraft_types2.js'));
    assert.ok(requests.some((u) => /^db-test\/A\.js$/.test(u)), 'requests the first database level');
    assert.ok(!requests.some((u) => /123456/.test(u) || /~/.test(u)), 'no database lookup for non-ICAO addresses');

    const fb = () => new Uint32Array(X.memory.buffer, X.fb(), W * H);
    const rgb = (v) => [v & 255, (v >> 8) & 255, (v >> 16) & 255];
    // aircraft sit around the receiver, which is the view centre after receiver.json
    const saturated = (x0, y0, x1, y1) => {
        const f = fb();
        let n = 0;
        for (let y = y0; y < y1; y++) for (let x = x0; x < x1; x++) {
            const [r, g, b] = rgb(f[y * W + x]);
            if (Math.max(r, g, b) - Math.min(r, g, b) > 90) n++;
        }
        return n;
    };
    const centre = saturated(W / 2 - 60, H / 2 - 60, W / 2 + 60, H / 2 + 60);
    assert.ok(centre > 300, `aircraft drawn near the receiver (${centre} coloured px)`);

    // TIS-B targets get a pink outline (225, 30, 125); B hides them
    const pink = () => {   /* map area around the receiver only, not the panel text */
        const f = fb(); let n = 0;
        for (let y = H / 2 - 120; y < H / 2 + 120; y++) for (let x = W / 2 - 160; x < W / 2 + 160; x++) {
            const [r, g, b] = rgb(f[y * W + x]);
            if (r > 200 && g < 60 && b > 100 && b < 150) n++;
        }
        return n;
    };
    const pinkOn = pink();
    assert.ok(pinkOn > 15, `TIS-B outline drawn (${pinkOn} px)`);
    X.key(66); X.frame(t += 16);
    const pinkOff = pink();
    assert.ok(pinkOff < pinkOn, `B hides TIS-B targets (${pinkOn} -> ${pinkOff} px)`);
    X.key(66); X.frame(t += 16);

    // selecting with N puts a selection ring (dark blue) on the map and fills the panel
    X.key(78); X.frame(t += 16);
    let ring = 0;
    for (const v of fb()) { const [r, g, b] = rgb(v); if (r < 40 && g > 45 && g < 80 && b > 140 && b < 180) ring++; }
    assert.ok(ring > 20, `selection ring drawn (${ring} px)`);
    // hovering that aircraft (found from its ring) shows a tooltip beside the pointer
    let rx = 0, ry = 0, rn = 0;
    fb().forEach((v, i) => { const [r, g, b] = rgb(v); if (r < 40 && g > 45 && g < 80 && b > 140 && b < 180) { rx += i % W; ry += Math.floor(i / W); rn++; } });
    rx /= rn; ry /= rn;
    X.key(27); X.frame(t);
    const noTip = fb().slice();
    const tipArea = (a, b) => { let n = 0; for (let y = 0; y < H; y++) for (let x = 0; x < W; x++) if (Math.abs(x - rx) > 14 && Math.abs(y - ry) > 14 && a[y * W + x] !== b[y * W + x]) n++; return n; };
    X.pointer(1, 1, rx, ry); X.frame(t);
    const tipPx = tipArea(fb(), noTip);
    assert.ok(tipPx > 3000, 'aircraft tooltip drawn: ' + tipPx);
    X.pointer(4, 1, 0, 0); X.frame(t);
    assert.ok(tipArea(fb(), noTip) < 100, 'tooltip gone when the pointer leaves');
    X.frame(t += 16);

    // the Classic map button asks the page to navigate
    X.pointer(0, 1, W - 40, 22); X.pointer(2, 1, W - 40, 22);
    assert.ok(requests.includes('open:classic.html'), 'Classic map button opens classic.html');

    // panning and zooming change the picture; zooming far out keeps it valid
    const before = fb().slice();
    X.pointer(0, 1, 400, 300); X.pointer(1, 1, 300, 250); X.pointer(2, 1, 300, 250); X.frame(t += 16);
    assert.notDeepStrictEqual(fb().slice(), before, 'drag pans the map');
    for (let i = 0; i < 20; i++) X.wheel(400, 300, 300);
    X.frame(t += 16);
    for (let i = 0; i < 40; i++) X.wheel(400, 300, -300);
    X.frame(t += 16);
    X.key(72); X.frame(t += 16);   /* home */

    // a failed aircraft.json does not break later updates
    queue.length = 0;
    t += 1100; X.frame(t);
    for (const [id] of queue.splice(0)) deliver(id, null, 503);
    step(2);
    assert.ok(saturated(W / 2 - 60, H / 2 - 60, W / 2 + 60, H / 2 + 60) > 300, 'still drawing after a failed fetch');

    // memory stays flat over many updates (every fetch body is freed)
    step(20);
    const mem0 = X.memory.buffer.byteLength;
    step(300);
    const mem1 = X.memory.buffer.byteLength;
    assert.ok(mem1 <= mem0 + 2 * 1048576, `memory grew from ${mem0} to ${mem1}`);

    // the map is dark by default (no saved settings)
    {
        const f = new Uint32Array(X.memory.buffer, X.fb(), W * H);
        let dark = 0; for (const v of f) if ((v & 255) + ((v >> 8) & 255) + ((v >> 16) & 255) < 330) dark++;
        assert.ok(dark > W * H * 0.5, 'dark map by default: ' + dark);
    }
    // range rings: Options, "Every 10 nm" (second column, row 4) draws closer rings, "Off" none
    {
        const shot = () => new Uint32Array(X.memory.buffer, X.fb(), W * H).slice();
        const diff = (a, b) => { let n = 0; for (let i = 0; i < a.length; i++) if (a[i] !== b[i]) n++; return n; };
        const opt = (c, r) => { const g = new Float32Array(X.memory.buffer, X.layout_debug(), 8); return [g[0] + c * g[2] + 60, g[1] + 8 + r * g[3] + g[3] / 2]; };
        const ring = (row) => { X.key(79); X.frame(t); const [x, y] = opt(1, row); X.pointer(0, 1, x, y); X.pointer(2, 1, x, y); X.key(27); X.frame(t); return shot(); };   /* same time: aircraft stay put */
        X.frame(t += 16);
        const r50 = ring(16), r10 = ring(14), off = ring(13), again50 = ring(16);
        assert.ok(diff(r50, r10) > 400, 'ring spacing changes the rings: ' + diff(r50, r10));
        assert.ok(diff(r50, off) > 400, 'rings off removes them: ' + diff(r50, off));
        assert.ok(diff(r50, again50) < 50, 'back to 50 nm');
    }

    // resizing reallocates the framebuffer
    X.resize(640, 480, 2); X.frame(t += 16);
    X.resize(W, H, 1); X.frame(t += 16);
    console.log(`plotter.wasm tests passed (${requests.length} requests, memory ${(mem1 / 1048576).toFixed(1)} MB)`);
}

// ---- minimal Mapbox Vector Tile encoder (OpenMapTiles layer and key names) ----
const varint = (n, out) => { while (n > 127) { out.push((n & 127) | 128); n = Math.floor(n / 128); } out.push(n); };
const zz = (n) => ((n << 1) ^ (n >> 31)) >>> 0;
const key = (f, wt, out) => varint(f * 8 + wt, out);
const bytes = (f, b, out) => { key(f, 2, out); varint(b.length, out); for (const x of b) out.push(x); };
const utf8 = (s) => [...Buffer.from(s, 'utf8')];
function geometry(type, rings) {
    const g = [];
    let cx = 0, cy = 0;
    for (const r of rings) {
        const pts = type === 3 ? r.slice(0, -1) : r;   /* polygons close with ClosePath */
        g.push(1 | (1 << 3), zz(pts[0][0] - cx), zz(pts[0][1] - cy));
        [cx, cy] = pts[0];
        if (pts.length > 1) {
            g.push(2 | ((pts.length - 1) << 3));
            for (const [x, y] of pts.slice(1)) { g.push(zz(x - cx), zz(y - cy)); cx = x; cy = y; }
        }
        if (type === 3) g.push(7 | (1 << 3));
    }
    return g;
}
function layer(name, feats) {
    const keys = [], vals = [], out = [];
    key(15, 0, out); varint(2, out);
    bytes(1, utf8(name), out);
    for (const ft of feats) {   /* features before keys/values, as real tiles have them */
        const tags = [];
        for (const [k, v] of Object.entries(ft.tags)) {
            if (!keys.includes(k)) keys.push(k);
            if (!vals.includes(v)) vals.push(v);
            tags.push(keys.indexOf(k), vals.indexOf(v));
        }
        const fo = [], tb = [], gb = [];
        tags.forEach((x) => varint(x, tb));
        bytes(2, tb, fo);
        key(3, 0, fo); varint(ft.type, fo);
        geometry(ft.type, ft.rings).forEach((x) => varint(x, gb));
        bytes(4, gb, fo);
        bytes(2, fo, out);
    }
    for (const k of keys) bytes(3, utf8(k), out);
    for (const v of vals) {
        const vb = [];
        if (typeof v === 'string') bytes(1, utf8(v), vb); else { key(4, 0, vb); varint(v, vb); }
        bytes(4, vb, out);
    }
    key(5, 0, out); varint(4096, out);
    return out;
}
const tileOf = (layers) => { const out = []; for (const l of layers) bytes(3, l, out); return Buffer.from(out); };

const ROAD_Y = 3000;
const TEST_TILE = tileOf([
    layer('water', [{ type: 3, tags: { class: 'lake' }, rings: [[[0, 0], [0, 4096], [1600, 4096], [1600, 0], [0, 0]].reverse()] }]),
    layer('transportation', [{ type: 2, tags: { class: 'primary' }, rings: [[[-64, ROAD_Y], [4160, ROAD_Y]]] }]),
    layer('transportation_name', [{ type: 2, tags: { class: 'primary', name: 'Main Street' }, rings: [[[-64, ROAD_Y], [4160, ROAD_Y]]] }]),
    layer('place', [[2600, 900], [3600, 1500], [2400, 2200], [3400, 3600]].map(([x, y], i) => (
        { type: 1, tags: { class: 'city', name: 'Testville ' + i, 'name:latin': 'Testvillé ' + i, rank: 3 }, rings: [[[x, y]]] }))),
    layer('poi', [{ type: 1, tags: { class: 'cafe', name: 'Ignored' }, rings: [[[100, 100]]] }]),
]);

async function osmTest() {
    let X;
    const requests = [], queue = [];
    const str = (p, n) => Buffer.from(new Uint8Array(X.memory.buffer, p, n)).toString('latin1');
    const env = {
        fetch(id, p, n) { requests.push(str(p, n)); queue.push([id, str(p, n)]); },
        log(p, n) { const m = str(p, n); if (/OSM/.test(m)) throw new Error(m); }, cursor() {}, page() {}, open() {}, post() {}, store() {},
    };
    const { instance } = await WebAssembly.instantiate(fs.readFileSync(path.join(html, 'plotter.wasm')), { env });
    X = instance.exports;
    const deliver = (id, body, status = 200) => {
        if (body == null) { X.fetched(id, 0, 0, status); return; }
        const q = X.alloc(body.length);
        new Uint8Array(X.memory.buffer, q, body.length).set(body);
        X.fetched(id, q, body.length, status);
    };
    let missing = 0;
    const pump = () => {
        while (queue.length) {
            const [id, url] = queue.shift();
            if (url === 'basemap.bin') deliver(id, fs.readFileSync(path.join(html, 'basemap.bin')));
            else if (url === 'data/receiver.json') deliver(id, Buffer.from(JSON.stringify({ lat: RX.lat, lon: RX.lon })));
            else if (url === 'data/aircraft.json') deliver(id, Buffer.from(JSON.stringify({ now: 1, aircraft: [] })));
            else if (/^osm\/\d+\/\d+\/\d+\.pbf$/.test(url)) {
                if (/7\/\d+\.pbf$/.test(url)) { missing++; deliver(id, null, 404); }   /* some tiles do not exist */
                else deliver(id, TEST_TILE);
            } else deliver(id, null, 404);
        }
    };
    const cfg = Buffer.from('basemap=basemap.bin\ndb=db-test\nclassic=classic.html\nosm=osm\nlat=35.47\nlon=-97.52\nzoom=13.5\nsettings=v=2&dk=0\n');
    new Uint8Array(X.memory.buffer, X.config_buf(), cfg.length).set(cfg);
    X.init(cfg.length);
    X.resize(W, H, 1);
    let t = 1000;
    for (let i = 0; i < 10; i++) { X.frame(t += 200); pump(); }

    const tiles = requests.filter((u) => u.startsWith('osm/') && !u.startsWith('osm/relief/'));
    const relief = requests.filter((u) => u.startsWith('osm/relief/'));
    assert.ok(relief.length >= 2 && relief.every((u) => /^osm\/relief\/12\/\d+\/\d+\.bin$/.test(u)), 'terrain relief tiles at zoom 12: ' + relief.join(' '));
    assert.ok(tiles.length >= 2 && tiles.every((u) => /^osm\/12\/\d+\/\d+\.pbf$/.test(u)), 'requests zoom-12 tiles: ' + tiles.join(' '));
    assert.strictEqual(new Set(tiles).size, tiles.length, 'each tile is requested once');

    const f = new Uint32Array(X.memory.buffer, X.fb(), W * H);
    const count = (r, g, b, tol = 0) => {
        let n = 0;
        for (let i = 0; i < W * H; i++) {
            const v = f[i];
            if (Math.abs((v & 255) - r) <= tol && Math.abs(((v >> 8) & 255) - g) <= tol && Math.abs(((v >> 16) & 255) - b) <= tol) n++;
        }
        return n;
    };
    const water = count(170, 200, 222), land = count(241, 238, 230), road = count(251, 226, 175);
    assert.ok(water > W * H * 0.2 && land > W * H * 0.2, `water and land from the tile (${water}, ${land} px)`);
    assert.ok(road > 500, `primary road drawn (${road} px)`);
    assert.ok(count(35, 35, 45) > 20, 'city label drawn');
    assert.ok(count(55, 55, 65, 12) > 20, 'street name drawn');

    // while dragging, the moved image plus the newly drawn strips match a full redraw
    X.pointer(0, 1, 400, 300); X.pointer(1, 1, 363, 323); X.frame(t += 16);
    const during = f.slice();
    X.pointer(2, 1, 363, 323); X.frame(t += 16);
    let diff = 0;
    for (let i = 0; i < W * H; i++) if (during[i] !== f[i]) diff++;
    assert.ok(diff < W * H * 0.04, `dragged image matches the full redraw (${(100 * diff / W / H).toFixed(1)}% differ, labels only)`);
    assert.ok(diff > 0, 'labels are redrawn after the drag');

    // panning far across many tiles: the cache evicts, memory stays bounded
    const mem0 = X.memory.buffer.byteLength;
    for (let i = 0; i < 400; i++) {
        X.pointer(0, 1, 700, 300); X.pointer(1, 1, 100, 300); X.pointer(2, 1, 100, 300);
        X.frame(t += 200); pump(); X.frame(t += 1); pump();
    }
    const mem1 = X.memory.buffer.byteLength;
    const all = requests.filter((u) => u.startsWith('osm/')).length;
    assert.ok(all > 300, `kept requesting tiles while panning (${all})`);
    assert.ok(missing > 0, 'missing tiles were requested too');
    assert.ok(mem1 <= mem0 + 16 * 1048576, `memory grew from ${mem0} to ${mem1}`);
    console.log(`OSM tile tests passed (${all} tiles, memory ${(mem1 / 1048576).toFixed(1)} MB)`);
}

// ---- trail history, the aircraft list, label options and routes ----
async function featuresTest() {
    const W = 1280, H = 800;
    let X;
    const queue = [], posts = [], stored = [], logs = [];
    let tick = 0;
    const str = (p, n) => Buffer.from(new Uint8Array(X.memory.buffer, p, n)).toString('latin1');
    const env = {
        fetch(id, p, n) { queue.push([id, str(p, n)]); },
        post(id, p, n, b, bn) { posts.push({ id, url: str(p, n), body: JSON.parse(str(b, bn)) }); },
        store(p, n) { stored.push(str(p, n)); },
        log(p, n) { logs.push(str(p, n)); }, cursor() {}, page() {}, open() {},
    };
    const { instance } = await WebAssembly.instantiate(fs.readFileSync(path.join(html, 'plotter.wasm')), { env });
    X = instance.exports;
    const deliver = (id, body, status = 200) => {
        if (body == null) { X.fetched(id, 0, 0, status); return; }
        const b = Buffer.from(body);
        const q = X.alloc(b.length);
        new Uint8Array(X.memory.buffer, q, b.length).set(b);
        X.fetched(id, q, b.length, status);
    };
    const NOW = 1700000000;
    /* history: TEST0 (a00000) flew a straight line 0.3 degrees north-west of the receiver, 10 to 2 minutes ago */
    const snap = (k) => ({ now: NOW - 600 + k * 5, messages: k, aircraft: [
        ['a00000', 20000, 300, 90, RX.lat + 0.3, RX.lon - 0.5 + k * 0.004, 0.5, 'adsb_icao', 'TEST0', 10],
        ['a00001', 'ground', 0, null, RX.lat - 0.3, RX.lon - 0.4, 0.5, 'adsb_icao', null, 10],
        ['ffffff', 5000, 100, 0, 1, 1, 0.5, 'adsb_icao', null, 10],   /* not received now: ignored */
    ] });
    const chunk = (k0) => JSON.stringify({ files: Array.from({ length: 50 }, (_, i) => snap(k0 + i)) });
    const chunkName = (k) => 'chunk_' + ((NOW - 600 + k * 5) * 1000) + '.gz';
    const served = [];
    const pump = () => {
        while (queue.length) {
            const [id, url] = queue.shift();
            served.push(url);
            if (url === 'basemap.bin') deliver(id, fs.readFileSync(path.join(html, 'basemap.bin')));
            else if (url === 'data/receiver.json') deliver(id, JSON.stringify({ refresh: 1000, lat: RX.lat, lon: RX.lon }));
            else if (url === 'data/aircraft.json') deliver(id, aircraftJson(12, tick).replace(/"now":\d+/, '"now":' + (NOW + tick)));
            else if (url === 'chunks/chunks.json') deliver(id, JSON.stringify({ chunks: ['chunk_1000.gz', chunkName(50), chunkName(100), 'current_large.gz', 'current_small.gz'] }));
            else if (url === 'chunks/' + chunkName(50)) deliver(id, chunk(0));
            else if (url === 'chunks/' + chunkName(100)) deliver(id, chunk(50));
            else if (url === 'chunks/current_large.gz') deliver(id, JSON.stringify({ files: [] }));
            else deliver(id, null, 404);
        }
    };
    const cfg = Buffer.from('basemap=basemap.bin\ndb=db-test\nchunks=chunks\nroutes=http://routes.test/routeset\nroutes_on=1\nsettings=lf=17&tr=1&v=2&dk=0\n');
    new Uint8Array(X.memory.buffer, X.config_buf(), cfg.length).set(cfg);
    X.init(cfg.length);
    X.resize(W, H, 1);
    let t = 1000;
    const step = (n = 1) => { for (let i = 0; i < n; i++) { t += 1100; tick++; X.frame(t); pump(); X.frame(t + 1); } };
    step(4);

    // history: chunks.json, then the chunks of the last hour (not the old one), oldest first
    assert.ok(served.includes('chunks/chunks.json'), 'asks for chunks.json');
    assert.ok(!served.includes('chunks/chunk_1000.gz'), 'skips chunks older than an hour');
    const ci = [chunkName(50), chunkName(100), 'current_large.gz', 'current_small.gz'].map((n) => served.indexOf('chunks/' + n));
    assert.ok(ci.every((v, i) => v >= 0 && (!i || v > ci[i - 1])), 'chunks fetched in order: ' + ci);
    const hl = logs.find((m) => /trail history/.test(m));
    const pts = hl ? +hl.match(/(\d+) points/)[1] : 0;
    assert.ok(pts >= 2 && pts < 100, 'history thinned to a few points: ' + hl);

    const fb = () => new Uint32Array(X.memory.buffer, X.fb(), W * H);
    const rgb = (v) => [v & 255, (v >> 8) & 255, (v >> 16) & 255];
    const count = (x0, y0, x1, y1, test) => {
        const f = fb(); let n = 0;
        for (let y = Math.max(0, y0); y < Math.min(H, y1); y++) for (let x = Math.max(0, x0); x < Math.min(W, x1); x++) if (test(rgb(f[y * W + x]))) n++;
        return n;
    };
    const sat = ([r, g, b]) => Math.max(r, g, b) - Math.min(r, g, b) > 90;
    // the history line is north-west of the receiver; Home puts the receiver in the middle of
    // the map left of the list (the list covers the right side); trails are on (tr=1)
    X.key(72); X.frame(t += 16);
    const lay = new Float32Array(X.memory.buffer, X.layout_debug(), 8), RXS = lay[6] / 2;
    assert.ok(lay[6] > W * 0.4 && lay[6] < W, 'list open on the right: ' + lay[6]);
    for (let i = 0; i < 3; i++) X.wheel(RXS, H / 2, -300);
    X.frame(t += 16);
    const HR = [RXS - 200, H / 2 - 120, RXS - 15, H / 2 - 15];   /* where the history line is */
    const histPx = count(...HR, sat);
    X.key(84); X.frame(t += 16);   /* trails off */
    const noTrail = count(...HR, sat);
    X.key(84); X.frame(t += 16);
    assert.ok(histPx > noTrail + 40, `history trail drawn (${noTrail} -> ${histPx} px)`);

    // the list is open on a wide window: a white panel on the right with dark rows
    const panelPx = count(W - 500, 70, W - 20, 300, ([r, g, b]) => r > 235 && g > 235 && b > 235);
    assert.ok(panelPx > 50000, 'aircraft list panel drawn: ' + panelPx);
    // header click sorts and is saved
    stored.length = 0;
    X.pointer(0, 1, W - 590, 87); X.pointer(2, 1, W - 590, 87); X.frame(t += 16);
    assert.ok(stored.length && /so=0/.test(stored.at(-1)), 'callsign header sorts: ' + stored.at(-1));
    // clicking a row selects it (dark blue row)
    const blueRow = () => count(W - 620, 100, W - 20, H - 40, ([r, g, b]) => r === 40 && g === 80 && b === 170);
    assert.strictEqual(blueRow(), 0);
    X.pointer(0, 1, W - 450, 130); X.pointer(2, 1, W - 450, 130); X.frame(t += 16);
    assert.ok(blueRow() > 1000, 'clicked row is selected: ' + blueRow());
    // the wheel over the list scrolls it, not the map
    X.wheel(W - 300, 300, 300); X.frame(t += 16);
    X.key(65); X.frame(t += 16);   /* A closes the list */
    assert.ok(count(W - 500, 70, W - 20, 300, ([r, g, b]) => r > 235 && g > 235 && b > 235) < panelPx / 2, 'A hides the list');
    assert.ok(/ls=0/.test(stored.at(-1)), 'list state saved');
    X.key(65); X.frame(t += 16);
    X.key(27); X.frame(t += 16);

    // routes: one batched POST of callsigns at most every 30 s
    assert.strictEqual(posts.length, 1, 'one route request so far');
    assert.strictEqual(posts[0].url, 'http://routes.test/routeset');
    assert.ok(posts[0].body.planes.length >= 10 && posts[0].body.planes.every((p) => /^TEST\d+$/.test(p.callsign) && p.lat && p.lng), 'batched callsigns with positions');
    const answer = JSON.stringify(posts[0].body.planes.map((p) => ({ callsign: p.callsign, _airports: [{ icao: 'KOKC', iata: 'OKC' }, { icao: 'KDFW', iata: 'DFW' }] })));
    deliver(posts[0].id, answer);
    // route shown in labels once the Route field is on: Options, then the Route row
    const routeTxt = () => count(0, 0, W - 640, H, ([r, g, b]) => r === 40 && g === 70 && b === 140);
    assert.strictEqual(routeTxt(), 0, 'no route text before it is chosen');
    X.key(79); X.frame(t += 16);   /* O: options */
    stored.length = 0;
    const opt = (c, r) => { const g = new Float32Array(X.memory.buffer, X.layout_debug(), 8); return [g[0] + c * g[2] + 60, g[1] + 8 + r * g[3] + g[3] / 2]; };
    const click = ([x, y]) => { X.pointer(0, 1, x, y); X.pointer(2, 1, x, y); };
    click(opt(0, 8)); X.frame(t += 16);   /* "Route" */
    assert.ok(/lf=25/.test(stored.at(-1)), 'route label field saved: ' + stored.at(-1));
    click(opt(0, 22)); X.frame(t += 16);   /* list columns: "Registration" off */
    assert.ok(/&lc=2(&|$)/.test(stored.at(-1)), 'registration column hidden and saved: ' + stored.at(-1));
    click(opt(0, 22)); X.frame(t += 16);   /* and back on */
    assert.ok(!/&lc=/.test(stored.at(-1)), 'all columns again: ' + stored.at(-1));
    click(opt(0, 2)); X.frame(t += 16);   /* labels "Always" */
    assert.ok(/lb=1/.test(stored.at(-1)), 'labels always saved: ' + stored.at(-1));
    X.key(27); X.frame(t += 16);
    assert.ok(routeTxt() > 30, 'routes drawn in labels: ' + routeTxt());
    step(5);
    assert.strictEqual(posts.length, 1, 'no second route request within 30 s');

    // lead lines: 3 minutes on draws dots ahead of the aircraft, Off removes them
    const shot = () => new Uint32Array(X.memory.buffer, X.fb(), W * H).slice();
    X.key(79); X.frame(t += 16);
    click(opt(1, 23));   /* second column: "3 minutes" */
    assert.ok(/ld=180/.test(stored.at(-1)), 'lead lines saved: ' + stored.at(-1));
    X.key(27); X.frame(t += 16);
    const withLead = shot();
    X.key(79);
    X.frame(t); click(opt(1, 19));   /* "Off" */
    assert.ok(/ld=0/.test(stored.at(-1)), 'lead lines off saved');
    X.key(27); X.frame(t);
    const noLead = shot();
    let leadPx = 0;
    for (let i = 0; i < withLead.length; i++) if (withLead[i] !== noLead[i]) leadPx++;
    assert.ok(leadPx > 300, 'lead line dots drawn: ' + leadPx);

    // memory stays flat with the list open
    const mem0 = X.memory.buffer.byteLength;
    step(200);
    assert.ok(X.memory.buffer.byteLength <= mem0 + 2 * 1048576, 'memory flat');
    console.log(`feature tests passed (${pts} history points, ${posts.length} route requests)`);
}

// a first visit: no saved settings and no route lookups in config.js
async function defaultsTest() {
    let X;
    const stored = [];
    const str = (p, n) => Buffer.from(new Uint8Array(X.memory.buffer, p, n)).toString('latin1');
    const env = { fetch() {}, log() {}, cursor() {}, page() {}, open() {}, post() {}, store(p, n) { stored.push(str(p, n)); } };
    ({ instance: { exports: X } } = await WebAssembly.instantiate(fs.readFileSync(path.join(html, 'plotter.wasm')), { env }));
    const cfg = Buffer.from('basemap=basemap.bin\nroutes=http://routes.test/routeset\nsettings=\n');
    new Uint8Array(X.memory.buffer, X.config_buf(), cfg.length).set(cfg);
    X.init(cfg.length); X.resize(1000, 700, 1); X.frame(16);
    X.key(66); X.key(66); X.frame(32);   // TIS-B off and on again: the settings are saved, as they were
    const s = Object.fromEntries(stored.at(-1).split('&').map((kv) => kv.split('=')));
    const want = {
        lb: '-1',                 // labels automatic, by zoom
        lf: String(1 | 4 | 8 | 16 | 32),   // callsign, type, route, altitude, speed
        rt: '0',                  // no route lookups
        hm: '60',                 // an hour of trails at page load
        dk: '1',                  // dark map
        ov: String(2 | 4 | 128 | 256 | 512),   // airspace, runways, FAA TFRs and delays, approach radar, TFMS positions
        rr: '100', ld: '0',       // range rings every 100 nm, no lead lines
        fw: String(32 | 64 | 256), fa: '8000',   // METAR / TAF stations, PIREPs, ground stations; icing level 8,000 ft
        fl: '0', fs: '7', fm: '0', hi: '1', cl: '0',   // all altitudes and sources, interesting aircraft marked, no grouping
        al: '3',                  // emergency squawks and the watch list, no browser notifications
        ua: '0', us: '0', ud: '0', // feet, knots, nautical miles
    };
    for (const [k, v] of Object.entries(want)) assert.strictEqual(s[k], v, `default ${k}: ${stored.at(-1)}`);
    assert.ok(!('lc' in s), 'every list column shown');
    console.log('default settings tests passed');
}

main().then(osmTest).then(featuresTest).then(defaultsTest).catch((e) => { console.error(e); process.exit(1); });
