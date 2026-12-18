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
        log() {}, cursor() {}, open(p, n) { requests.push('open:' + str(p, n)); },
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
    X.key(27); X.frame(t += 16);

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
        log(p, n) { const m = str(p, n); if (/OSM/.test(m)) throw new Error(m); }, cursor() {}, open() {},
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
    const cfg = Buffer.from('basemap=basemap.bin\ndb=db-test\nclassic=classic.html\nosm=osm\nlat=35.47\nlon=-97.52\nzoom=13.5\n');
    new Uint8Array(X.memory.buffer, X.config_buf(), cfg.length).set(cfg);
    X.init(cfg.length);
    X.resize(W, H, 1);
    let t = 1000;
    for (let i = 0; i < 10; i++) { X.frame(t += 200); pump(); }

    const tiles = requests.filter((u) => u.startsWith('osm/'));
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

main().then(osmTest).catch((e) => { console.error(e); process.exit(1); });
