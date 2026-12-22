#!/usr/bin/env node
// Tests for a server without a receiver position (readsb as a network-only aggregator):
// the airport board covers every airport.
//   node tests/test_no_receiver.js     (after wasm/build.sh)
'use strict';
const assert = require('assert'), fs = require('fs'), path = require('path');
const html = path.join(__dirname, '..', 'html');

// opens the board page's module; receiver is the text of receiver.json (null: not there yet)
async function open(receiver) {
    const o = { receiver, land: null, asked: [], X: null };
    const NOW = 1700000000, queue = [];
    let X;
    const str = (p, n) => Buffer.from(new Uint8Array(X.memory.buffer, p, n)).toString('latin1');
    const env = { fetch(id, p, n) { queue.push([id, str(p, n)]); }, post() {}, log() {}, cursor() {}, open() {}, store() {}, page() {} };
    ({ instance: { exports: X } } = await WebAssembly.instantiate(fs.readFileSync(path.join(html, 'plotter.wasm')), { env }));
    let tick = 0, t = 1000;
    const pump = () => {
        while (queue.length) {
            const [id, url] = queue.shift(); o.asked.push(url);
            const body = url === 'basemap.bin' || url === 'aero.bin' ? fs.readFileSync(path.join(html, url))
                : url === 'data/receiver.json' ? o.receiver
                    : url === 'data/aircraft.json' ? JSON.stringify({ now: NOW + tick, messages: 1, aircraft: o.land ? o.land(tick) : [] }) : null;
            if (body == null) { X.fetched(id, 0, 0, 404); continue; }
            const b = Buffer.from(body), q = X.alloc(b.length); new Uint8Array(X.memory.buffer, q, b.length).set(b); X.fetched(id, q, b.length, 200);
        }
    };
    const cfg = Buffer.from('basemap=basemap.bin\ndb=db-test\nchunks=chunks\naero=aero.bin\nsettings=lb=1&ov=4&v=6&hm=0\nembed=1\n');
    new Uint8Array(X.memory.buffer, X.config_buf(), cfg.length).set(cfg);
    X.init(cfg.length); X.resize(600, 500, 1);
    o.step = (n = 1) => { for (let i = 0; i < n; i++) { t += 1100; tick++; X.frame(t); pump(); X.frame(t + 1); } };
    o.tick = () => tick;
    o.board = (id) => { const b = Buffer.from(id); new Uint8Array(X.memory.buffer, X.q_buf(), b.length).set(b); const p = X.board_json(b.length), m = new Uint8Array(X.memory.buffer); let e = p; while (m[e]) e++; return JSON.parse(Buffer.from(m.subarray(p, e)).toString('latin1')); };
    o.X = X;
    return o;
}

(async () => {
    // no position in receiver.json
    let o = await open('{"refresh":1000,"history":1}');
    o.step(4);
    let j = o.board('KDFW');
    assert.ok(o.asked.includes('aero.bin'), 'the airport data is asked for');
    assert.ok(o.asked.includes('extras/flights.json'), 'and the FAA data');
    assert.ok(j.ready === 1 && j.ap.id === 'KDFW' && j.ap.rw.length >= 7, JSON.stringify(j).slice(0, 200));
    assert.ok(!('rx' in j) && !('dist' in j.ap), 'no distance from a receiver nobody knows the place of');

    // landings on both coasts at once, on runways taken from the boards: both are found
    const runs = ['KLAX', 'KBOS'].map((id, i) => { const ap = o.board(id).ap, r = ap.rw.find((w) => w[6] > 7000); return { id, ap, r, hex: `a0000${i + 1}`, cs: `TST${i + 1}` }; });
    const t0 = o.tick(), N = 90;
    o.land = (tick) => runs.map(({ ap, r, hex, cs }) => {
        const k = tick - t0, cl = Math.cos(ap.lat * Math.PI / 180);
        const ex = (r[5] - r[3]) * 60 * cl, ey = (r[4] - r[2]) * 60, len = Math.hypot(ex, ey), ux = ex / len, uy = ey / len;
        const s = -2.5 + k * 130 / 3600;   // nm along the runway from its first threshold
        return { hex, flight: cs, alt_baro: s > 0.2 ? 'ground' : Math.round(ap.elev + 60 - Math.min(s, 0) * 318), gs: 130, track: (Math.atan2(ux, uy) * 180 / Math.PI + 360) % 360,
            lat: r[2] + uy * s / 60, lon: r[3] + ux * s / 60 / cl, seen: 0, seen_pos: 0, messages: k };
    });
    o.step(N);
    for (const { id, r, cs } of runs) {
        j = o.board(id);
        assert.deepStrictEqual(j.ev.map((e) => [e[0], e[1], e[4]]), [[1, cs, r[0]]], `${id}: ${JSON.stringify(j.ev)}`);
    }
    assert.deepStrictEqual(j.busy.map((b) => b[0]).sort(), ['KBOS', 'KLAX']);

    // with a position: the airports around it, as before
    o = await open('{"refresh":1000,"lat":36.1612,"lon":-97.0857}');
    o.step(4);
    j = o.board('KDFW');
    assert.ok(j.ready === 1 && Math.abs(j.rx[0] - 36.1612) < 1e-4 && j.ap.dist > 150 && j.ap.dist < 250);

    // receiver.json not there yet: wait for it, and do not take that for "no position"
    o = await open(null);
    o.step(6);
    assert.ok(o.board('KDFW').ready === 0 && !o.asked.includes('aero.bin'));
    o.receiver = '{"refresh":1000,"lat":36.1612,"lon":-97.0857}';
    o.step(8);
    j = o.board('KDFW');
    assert.ok(j.ready === 1 && j.rx, 'the position came later');
    console.log('no-receiver tests passed');
})().catch((e) => { console.error(e); process.exit(1); });
