#!/usr/bin/env node
// Tests for the WebAssembly plotter's coverage outline, statistics, alerts and
// watch list, Find box and filters, units, shareable URL, traffic replay,
// airspace and runways, touch taps and the phone layout.
//   node tests/test_plotter_extras.js     (after wasm/build.sh)
'use strict';
const assert = require('assert');
const fs = require('fs');
const path = require('path');

const html = path.join(__dirname, '..', 'html');
const RX = { lat: 36.1612, lon: -97.0857 };   /* next to Stillwater (KSWO), so runways are close */
const NOW = 1700000000;

function aircraftJson(t) {
    const list = [];
    for (let i = 0; i < 12; i++) {
        list.push({
            hex: (0xa00000 + i).toString(16), type: 'adsb_icao', flight: 'TEST' + i + '  ',
            alt_baro: 1000 + i * 3000, gs: 250, track: (i * 37) % 360, baro_rate: 1200, squawk: i === 5 ? '7700' : '1200', category: 'A3',
            lat: RX.lat + 0.1 * Math.sin(i + t / 10), lon: RX.lon + 0.1 * Math.cos(i + t / 10), seen_pos: 0.4, seen: 0.2,
            rssi: -20, messages: 100 + t, mlat: [], tisb: [],
        });
    }
    return JSON.stringify({ now: NOW + t, messages: 1000 * t, aircraft: list });
}

async function run() {
    const W = 1280, H = 800;
    let X;
    const queue = [], stored = [], pages = [];
    let tick = 0;
    const str = (p, n) => Buffer.from(new Uint8Array(X.memory.buffer, p, n)).toString('latin1');
    const cstr = (p) => { const m = new Uint8Array(X.memory.buffer); let e = p; while (m[e]) e++; return Buffer.from(m.subarray(p, e)).toString('latin1'); };
    const env = {
        fetch(id, p, n) { queue.push([id, str(p, n)]); },
        post() {}, log() {}, cursor() {}, open() {},
        store(p, n) { stored.push(str(p, n)); },
        page(k, p, n) { pages.push([k, str(p, n)]); },
    };
    ({ instance: { exports: X } } = await WebAssembly.instantiate(fs.readFileSync(path.join(html, 'plotter.wasm')), { env }));
    const deliver = (id, body, status = 200) => {
        if (body == null) { X.fetched(id, 0, 0, status); return; }
        const b = Buffer.from(body), q = X.alloc(b.length);
        new Uint8Array(X.memory.buffer, q, b.length).set(b);
        X.fetched(id, q, b.length, status);
    };
    /* history: HIST1 (b00001) flew east 10 to 2 minutes ago and is gone now */
    const snap = (k) => ({ now: NOW - 600 + k * 5, aircraft: [
        ['b00001', 15000, 300, 90, RX.lat + 0.2, RX.lon - 0.5 + k * 0.004, 0.5, 'C172', 'HIST1', 10],
    ] });
    const outline = { actualRange: { last24h: { points: Array.from({ length: 36 }, (_, i) => [RX.lat + 1.5 * Math.cos(i / 36 * 2 * Math.PI), RX.lon + 1.9 * Math.sin(i / 36 * 2 * Math.PI), 30000]) } } };
    const stats = { now: NOW, last1min: { messages_valid: 40000, max_distance: 300000, position_count_by_type: { adsb_icao: 7000, adsr_icao: 100, mlat: 5 } },
        last15min: { max_distance: 400000 }, total: { start: NOW - 3 * 86400, max_distance: 500000 } };
    const served = [];
    const pump = () => {
        while (queue.length) {
            const [id, url] = queue.shift();
            served.push(url);
            if (url === 'basemap.bin') deliver(id, fs.readFileSync(path.join(html, 'basemap.bin')));
            else if (url === 'aero.bin') deliver(id, fs.readFileSync(path.join(html, 'aero.bin')));
            else if (url === 'data/receiver.json') deliver(id, JSON.stringify({ refresh: 1000, lat: RX.lat, lon: RX.lon }));
            else if (url === 'data/aircraft.json') deliver(id, aircraftJson(tick));
            else if (url === 'data/outline.json') deliver(id, JSON.stringify(outline));
            else if (url === 'data/stats.json') deliver(id, JSON.stringify(stats));
            else if (url === 'chunks/chunks.json') deliver(id, JSON.stringify({ chunks: ['chunk_' + (NOW * 1000) + '.gz'] }));
            else if (url === 'chunks/chunk_' + (NOW * 1000) + '.gz') deliver(id, JSON.stringify({ files: Array.from({ length: 100 }, (_, k) => snap(k)) }));
            else deliver(id, null, 404);
        }
    };
    const cfg = Buffer.from('basemap=basemap.bin\ndb=db-test\nchunks=chunks\naero=aero.bin\nsettings=v=3&dk=0&ls=0&al=7&cl=1\n');
    new Uint8Array(X.memory.buffer, X.config_buf(), cfg.length).set(cfg);
    X.init(cfg.length);
    X.resize(W, H, 1);
    let t = 1000;
    const step = (n = 1) => { for (let i = 0; i < n; i++) { t += 1100; tick++; X.frame(t); pump(); X.frame(t + 1); } };
    const state = () => cstr(X.state_debug());
    const sv = (k) => { const m = state().match(new RegExp('(?:^| )' + k + '=([^ ]*)')); return m ? m[1] : ''; };
    const info = () => cstr(X.info_text());
    const fb = () => new Uint32Array(X.memory.buffer, X.fb(), W * H);
    const count = (test, x0 = 0, y0 = 0, x1 = W, y1 = H) => {
        const f = fb(); let n = 0;
        for (let y = y0; y < y1; y++) for (let x = x0; x < x1; x++) { const v = f[y * W + x]; if (test(v & 255, (v >> 8) & 255, (v >> 16) & 255)) n++; }
        return n;
    };
    const click = (x, y, touch = 0) => { X.pointer(0, 1, x, y, touch); X.pointer(2, 1, x, y, touch); };
    const lay = () => new Float32Array(X.memory.buffer, X.layout_debug(), 8);
    const opt = (c, r) => { const g = lay(); return [g[0] + c * g[2] + 60, g[1] + 8 + r * g[3] + g[3] / 2]; };
    step(5);

    // coverage outline: data/outline.json is asked for once the receiver is known, and drawn in orange
    assert.ok(served.includes('data/outline.json'), 'asks for the outline');
    assert.strictEqual(+sv('outline'), 36, 'outline points: ' + state());
    X.key(72, 0); X.frame(t += 16);
    for (let i = 0; i < 2; i++) X.wheel(W / 2, H / 2, 300);   /* zoom out: the whole outline in view */
    X.frame(t += 16);
    const orange = count((r, g, b) => r > 120 && r - b > 60 && r - g > 30 && g - b > 15);   /* the outline blended at 40 % */
    assert.ok(orange > 300, 'outline drawn: ' + orange);

    // statistics: S opens the panel and fetches data/stats.json
    X.key(83, 0); step(1);
    assert.ok(served.includes('data/stats.json'), 'asks for stats.json');
    assert.strictEqual(sv('stats'), '2', 'stats loaded');
    assert.strictEqual(+sv('range'), 269, 'range since start in nm (500 km): ' + sv('range'));
    assert.ok(+sv('st_n') >= 2, 'aircraft count series from the history and live: ' + sv('st_n'));
    assert.ok(/st=1/.test(stored.at(-1)), 'statistics panel saved open');
    X.key(83, 0); X.frame(t += 16);

    // alerts: TEST5 squawks 7700: listed, and notified once (al=7 asked for notifications)
    assert.strictEqual(sv('alerts'), '1', 'one emergency: ' + state());
    const notes = pages.filter(([k]) => k === 1);
    assert.strictEqual(notes.length, 1, 'one notification: ' + JSON.stringify(notes));
    assert.ok(/TEST5 squawking 7700 \(emergency\)/.test(notes[0][1]), notes[0][1]);
    step(2);
    assert.strictEqual(pages.filter(([k]) => k === 1).length, 1, 'not notified again');

    // watch list: N selects the nearest aircraft to the centre, W watches it (saved), W again stops
    X.key(78, 0); X.frame(t += 16);
    const sel = sv('sel');
    assert.ok(/^a0000/.test(sel), 'selected: ' + state());
    X.key(87, 0); X.frame(t += 16);
    assert.ok(/&wl=TEST\d+/.test(stored.at(-1)), 'watch saved: ' + stored.at(-1));
    assert.strictEqual(sv('watch'), '1');
    assert.ok(/Watching/.test(info()), 'info panel says watching');
    step(1);
    assert.strictEqual(sv('alerts'), sel === 'a00005' ? '1' : '2', 'watched aircraft alerts: ' + state());
    assert.strictEqual(pages.filter(([k]) => k === 1).length, sel === 'a00005' ? 1 : 2, 'notified when the watched aircraft is in range');
    X.key(87, 0); X.frame(t += 16);
    assert.strictEqual(sv('watch'), '0', 'watch removed');

    // shareable URL: the view and the selected aircraft go into the page URL
    X.frame(t += 1200);
    const url = pages.filter(([k]) => k === 0).at(-1)[1];
    assert.ok(/^lat=36\.\d+&lon=-97\.\d+&zoom=\d/.test(url) && new RegExp('&icao=' + sel).test(url) && /&ov=\d+/.test(url), 'page URL: ' + url);

    // Find: F opens the box, typed characters filter the map and the list, Enter selects, Esc closes
    X.key(27, 0); X.frame(t += 16);   /* deselect */
    const all = +sv('drawn');
    assert.ok(all >= 10, 'aircraft drawn: ' + state());
    assert.strictEqual(X.key(70, 102), 1, 'F used');
    for (const c of 'test1') X.key(c.toUpperCase().charCodeAt(0), c.charCodeAt(0));
    X.frame(t += 16);
    assert.strictEqual(sv('search'), '1:test1', 'typed: ' + state());
    assert.strictEqual(+sv('drawn'), 3, 'TEST1, TEST10, TEST11 shown: ' + state());
    X.key(13, 0); X.frame(t += 16);
    assert.ok(['a00001', 'a0000a', 'a0000b'].includes(sv('sel')), 'Enter selects a match: ' + sv('sel'));
    X.key(27, 0); X.frame(t += 16);
    assert.strictEqual(sv('search'), '0:', 'Esc closes and clears');
    X.key(27, 0); X.frame(t += 16);

    // Options, third column: altitude filter and units
    X.key(79, 0); X.frame(t += 16);
    assert.strictEqual(sv('cols'), '3', 'three Options columns on a wide window');
    click(...opt(2, 4)); X.frame(t += 16);   /* Above 30,000 ft */
    assert.ok(/fl=3/.test(stored.at(-1)), 'altitude filter saved');
    X.key(27, 0); X.frame(t += 16);
    assert.strictEqual(+sv('drawn'), 2, 'only TEST10 and TEST11 are above 30,000 ft: ' + state());
    X.key(79, 0); X.frame(t += 16);
    click(...opt(2, 1)); X.frame(t += 16);    /* All altitudes */
    click(...opt(2, 19)); X.frame(t += 16);   /* Metres */
    click(...opt(2, 21)); X.frame(t += 16);   /* km/h */
    click(...opt(2, 24)); X.frame(t += 16);   /* Kilometres */
    assert.ok(/ua=1&us=1&ud=1/.test(stored.at(-1)), 'units saved: ' + stored.at(-1));
    X.key(27, 0); X.key(78, 0); X.frame(t += 16);
    const txt = info();
    assert.ok(/Altitude\s+[\d,]+ m\b/.test(txt) && /km\/h/.test(txt) && / km at /.test(txt) && /m\/s/.test(txt), 'info in metric units:\n' + txt);
    X.key(79, 0); X.frame(t += 16);
    click(...opt(2, 18)); click(...opt(2, 20)); click(...opt(2, 23)); X.key(27, 0); X.frame(t += 16);
    assert.ok(/ua=0&us=0&ud=0/.test(stored.at(-1)), 'back to feet, knots and nm');
    assert.ok(/&cl=0/.test(stored.at(-1)), 'grouping turned off for settings saved before v4: ' + stored.at(-1));

    // traffic replay: R shows the map in the past from the history and live positions
    assert.ok(+sv('rp_total') > 20, 'positions kept: ' + state());
    assert.ok(+sv('rp_span') >= 590, 'about ten minutes to replay: ' + state());
    X.key(82, 0); X.frame(t += 16);
    assert.strictEqual(sv('rp'), '1', 'replay on');
    assert.ok(/replay \d\d:\d\d/.test(info()), 'info panel shows the replay time');
    assert.ok(+sv('rp_n') >= 1 && /HIST1|TEST/.test(info()) !== undefined, 'aircraft at the replay time: ' + state());
    const before = +sv('rp_t');
    X.key(80, 0);   /* P: play */
    for (let i = 0; i < 20; i++) X.frame(t += 100);
    assert.strictEqual(sv('playing'), '1');
    assert.ok(+sv('rp_t') < before, 'replay clock moves forward: ' + before + ' -> ' + sv('rp_t'));
    X.key(82, 0); X.frame(t += 16);
    assert.strictEqual(sv('rp'), '0', 'R again: live');

    // runways (and airspace) from aero.bin at airport zoom
    for (let i = 0; i < 12; i++) X.wheel(W / 2, H / 2, -300);
    X.key(72, 0);
    for (let i = 0; i < 7; i++) X.wheel(W / 2, H / 2, -300);   /* zoom 14 at the receiver (KSWO) */
    X.frame(t += 16); pump(); X.frame(t += 200); X.frame(t += 16);
    assert.ok(served.includes('aero.bin'), 'asks for aero.bin');
    assert.ok(/^2\/\d{3,}\/\d{4,}$/.test(sv('aero')), 'aero.bin loaded: ' + sv('aero'));
    const runway = count((r, g, b) => r === 70 && g === 74 && b === 88);
    assert.ok(runway > 500, 'runway pavement drawn: ' + runway);

    // touch: the first tap on an aircraft previews it (tooltip), the second selects it
    X.key(27, 0); X.key(72, 0); X.frame(t += 16);
    for (let i = 0; i < 2; i++) X.wheel(W / 2, H / 2, -300);
    step(1); X.frame(t += 16);
    const m = state().match(/first=(\w+),(-?\d+),(-?\d+)/);
    assert.ok(m, 'an aircraft on screen: ' + state());
    const [, fhex, fx, fy] = m;
    click(+fx, +fy, 1); X.frame(t += 16);
    assert.strictEqual(sv('sel'), '-', 'first tap does not select');
    assert.strictEqual(sv('tip'), fhex, 'first tap shows the tooltip: ' + state());
    X.frame(t += 400);
    const m2 = state().match(/first=(\w+),(-?\d+),(-?\d+)/);
    click(+m2[2], +m2[3], 1); X.frame(t += 16);
    assert.strictEqual(sv('sel'), fhex, 'second tap selects: ' + state());

    // phone layout: the toolbar wraps, the list runs along the bottom, Options has one column
    X.resize(375 * 2, 812 * 2, 2); X.frame(t += 16);
    assert.strictEqual(sv('compact'), '1');
    assert.strictEqual(sv('cols'), '1');
    assert.ok(lay()[5] > 40 * 2, 'toolbar in more than one row: ' + lay()[5]);
    X.key(65, 0); X.frame(t += 16);   /* A: the list */
    // the aircraft selected by the taps above: its details are a sheet along the bottom, in place of the list
    assert.ok(+sv('sheet') > 812 * 2 * 0.3, 'details along the bottom: ' + sv('sheet'));
    assert.strictEqual(sv('zoombtn'), '0', 'no + and - on a touch phone: pinch zooms');
    assert.ok(/Tap the map to close/.test(info()), 'the sheet says how to close it:\n' + info());
    X.key(27, 0); X.frame(t += 16);   /* Esc: the list again */
    assert.strictEqual(sv('sheet'), '0');
    assert.ok(lay()[7] > 812, 'list in the lower half: ' + lay()[7]);
    X.key(79, 0); X.frame(t += 16);
    X.wheel(375, 1000, 2000); X.frame(t += 16);
    assert.ok(lay()[1] < lay()[5], 'Options scrolls on a phone');

    const used = X.memory.buffer.byteLength / 1048576;
    console.log(`plotter extras tests passed (${sv('rp_total')} replay positions, memory ${used.toFixed(1)} MB)`);
}

run().catch((e) => { console.error(e); process.exit(1); });
