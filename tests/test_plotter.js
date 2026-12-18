#!/usr/bin/env node
// Checks html/plotter.wasm without a browser: it fetches what it should, parses
// synthetic aircraft.json/receiver.json, draws aircraft where they are, survives
// failed requests, and keeps memory flat across many updates.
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

main().catch((e) => { console.error(e); process.exit(1); });
