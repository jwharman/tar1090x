#!/usr/bin/env node
// Tests for the WebAssembly plotter's arrivals and departures board, range by
// altitude band, obstacles, "Seen today", interesting-aircraft marks, the
// aggregator comparison, the altitude profile and grouping when zoomed out.
//   node tests/test_plotter_insights.js     (after wasm/build.sh)
'use strict';
const assert = require('assert');
const fs = require('fs');
const path = require('path');

const html = path.join(__dirname, '..', 'html');
const RX = { lat: 36.1612, lon: -97.0857 };   /* Stillwater (KSWO): runway 17/35 runs north-south at -97.087 */
const NOW = 1700000000;

const later = { on: false, loiter: -1 };   /* loiter: minutes LOIT1 has circled, alone, or -1 */   /* the aircraft for the last checks: on final, and in or near a TFR */
const live = (hex, flight, lat, lon, alt, track, gs) => ({ hex, type: 'adsb_icao', flight, alt_baro: alt, gs, track, baro_rate: 0, category: 'A3',
    lat, lon, seen_pos: 0.4, seen: 0.2, rssi: -20, messages: 100, mlat: [], tisb: [] });
function aircraftJson(t) {
    const list = [];
    if (later.loiter >= 0) {   /* LOIT1 circles 5 nm round a point far from runways at about 4,500 ft, a minute a step */
        const m = later.loiter;
        return JSON.stringify({ now: NOW + t, messages: 1000 * t, aircraft: [Object.assign(live('e0000a', 'LOIT1   ', 37.2 + 5 / 60 * Math.sin(m / 3),
            -99.4 + 5 / 60 / 0.8 * Math.cos(m / 3), 4500 + 100 * (m % 3), 0, 100), { category: 'A1' })] });
    }
    list.push(live('d00001', 'SWD1    ', RX.lat - 1.6, RX.lon + 2.2, 2500, 30, 110));   /* just left KSWO */
    if (later.on) {
        /* FIN1 and FIN2 on final for runway 35 at KSWO (threshold 36.1525, -97.0866; field 964 ft), 4 and 9 nm out */
        list.push(live('f00001', 'FIN1    ', 36.1525 - 4 / 60, -97.0866, 964 + 1250, 0, 120), live('f00002', 'FIN2    ', 36.1525 - 9 / 60, -97.0866, 964 + 2800, 0, 140));
        /* FIN3 on final for KOKC 17R 7.7 nm out, a little nearer the line of 18 (closed, 3,079 ft, 0.1 nm west of 17R) */
        list.push(live('f00003', 'FIN3    ', 35.4059 + 7.7 / 60, -97.6070, 1295 + 2700, 180, 150));
        /* TFR1 inside the TFR, TFR2 4 nm south of it flying north at 180 kt, TFR3 over it above the ceiling */
        list.push(live('e00001', 'TFR1    ', RX.lat + 0.9, RX.lon - 0.3, 3000, 90, 100), live('e00002', 'TFR2    ', RX.lat + 0.9 - 0.05 - 4 / 60, RX.lon - 0.3, 3000, 0, 180),
            live('e00003', 'TFR3    ', RX.lat + 0.9, RX.lon - 0.28, 9000, 90, 200));
        /* OFF1 filed KOKC - KTUL but 70 nm south of that line; LOW1 a jet descending at 3,000 ft 43 nm from a long runway;
           EMG1 squawking 7700 next to the receiver */
        list.push(live('e00006', 'ONR1    ', 34.6, -96.4, 33000, 90, 450));   /* as far off the great circle, but on its filed route */
        list.push(live('e00004', 'OFF1    ', 34.6, -96.5, 33000, 90, 450), Object.assign(live('e00005', 'LOW1    ', 37.2, -99.4, 3000, 180, 200), { category: 'A3', baro_rate: -1200 }),
            Object.assign(live('f00009', 'EMG1    ', RX.lat + 0.005, RX.lon + 0.005, 8000, 200, 250), { squawk: '7700', category: 'A3',
                ias: 250, tas: 400, mach: 0.62, wd: 270, ws: 40, oat: -20, tat: 2, roll: 3.5, mag_heading: 198, true_heading: 202,
                nav_qnh: 1013.2, nav_altitude_fms: 8000, nav_heading: 200, nav_modes: ['autopilot', 'lnav'], version: 2, nic: 8, nac_p: 10,
                sil: 3, sil_type: 'perhour', tisb: ['gs', 'track'] }));
    }
    for (let i = 0; i < 12; i++) {
        list.push({
            hex: (0xa00000 + i).toString(16), type: 'adsb_icao', flight: 'TEST' + i + '  ',
            alt_baro: 20000 + i * 1000, gs: 250, track: (i * 37) % 360, baro_rate: 0, squawk: '1200', category: 'A3',
            lat: RX.lat + 0.6 + 0.02 * Math.sin(i + t / 10), lon: RX.lon + 0.6 + 0.02 * Math.cos(i + t / 10), seen_pos: 0.4, seen: 0.2,
            rssi: -20, messages: 100 + t, mlat: [], tisb: [],
        });
    }
    /* HOLD1 flies circles at 6,000 ft, turning 3 degrees a second (about 3.3 s of its time per tick) */
    const ang = t * 3.3 * 3 * Math.PI / 180;
    list.push({ hex: 'c00001', type: 'adsb_icao', flight: 'HOLD1   ', alt_baro: 6000, gs: 180, track: ((t * 3.3 * 3) % 360 + 360) % 360, baro_rate: 0, category: 'A3',
        lat: RX.lat - 1.6 + 0.016 * Math.sin(ang), lon: RX.lon - 1.6 - 0.02 * Math.cos(ang), seen_pos: 0.4, seen: 0.2, rssi: -20, messages: 100 + t, mlat: [], tisb: [] });
    return JSON.stringify({ now: NOW + t, messages: 1000 * t, aircraft: list });
}

/* history, 5 s apart: ARR1 lands on runway 35 (from the south, descending), DEP1 takes off from runway 17 (heading south) */
const snap = (k) => {
    const ac = [];
    if (k < 26) {   /* 120 kt north, 1,100 ft above the field descending 700 ft/min */
        const lat = 36.152 - 0.05 + k * 0.00278, alt = Math.round(964 + 1100 - k * 58);
        ac.push(['b00001', lat > 36.154 ? 'ground' : alt, 120, 0, lat, -97.0866, 0.5, 'C172', 'ARR1', 10]);
    }
    if (k >= 40 && k < 70) {   /* 140 kt south from the runway 17 threshold, climbing 1,200 ft/min */
        const j = k - 40;
        ac.push(['b00002', j < 3 ? 'ground' : 1000 + j * 100, 140, 180, 36.1723 - j * 0.00324, -97.0869, 0.5, 'B738', 'DEP1', 10]);
    }
    if (k >= 75 && k < 95) {   /* DEP2: first heard 2.5 nm past the runway 17 end, 2,600 ft up, climbing 1,500 ft/min */
        const j = k - 75;
        ac.push(['b00003', 964 + 2600 + j * 125, 150, 180, 36.152 - 0.0417 - j * 0.00347, -97.0866, 0.5, 'E75L', 'DEP2', 10]);
    }
    if (k >= 96 && k < 120) {   /* GA1: down final for runway 35 to 270 ft above the field, then climbing away at 1,500 ft/min */
        const j = k - 96, alt = j <= 16 ? 964 + 1200 - j * 58 : 964 + 1200 - 16 * 58 + (j - 16) * 125;
        ac.push(['b00005', alt, 120, 0, 36.152 - 0.06 + j * 0.00278, -97.0866, 0.5, 'B738', 'GA1', 10]);
    }
    if (k >= 20 && k < 40) {   /* LVL1: level 1,000 ft above the field on the runway 35 centre line, altitude jittering 25 ft */
        const j = k - 20;
        ac.push(['b00004', 1975 + (j % 2) * 25, 120, 0, 36.152 - 0.08 + j * 0.00278, -97.0866, 0.5, 'C172', 'LVL1', 10]);
    }
    /* KOKC's parallel runways 17L and 17R are 0.8 nm apart (17R threshold 35.4059, -97.6057; 35L 35.379; field 1,295 ft);
       a receiver 50 nm away hears aircraft only some miles out, where both are within the limits */
    if (k < 15) {   /* PAR1: down final for 17R from 5 nm, lost 2.3 nm out */
        const nm = 5 - k * 0.194;
        ac.push(['b00006', Math.round(1295 + nm * 318), 140, 180, 35.4059 + nm / 60, -97.6057, 0.5, 'A320', 'PAR1', 10]);
    }
    if (k >= 30 && k < 45) {   /* PAR2: off 35L, first heard 3 nm past the north end, climbing 2,000 ft/min northbound */
        const j = k - 30, nm = 3 + j * 0.25;
        ac.push(['b00007', Math.round(1295 + 2500 + j * 170), 180, 0, 35.4059 + nm / 60, -97.6057, 0.5, 'B737', 'PAR2', 10]);
    }
    return { now: NOW - 600 + k * 5, aircraft: ac };
};
const ring = (r) => Array.from({ length: 180 }, (_, i) => i % 3 ? null : [RX.lat + r * Math.cos(i / 90 * Math.PI), RX.lon + r * 1.2 * Math.sin(i / 90 * Math.PI)]);
const range = { days: 7, bins: 180, bands: [{ points: ring(0.8) }, { points: ring(1.6) }, { points: ring(2.4) }] };
const seen = { day: '2023-11-14', aircraft: 321, types: [['B738', 40], ['A320', 22]], operators: [['SWA', 30], ['AAL', 12]],
    interesting: [{ hex: 'a00003', flight: 'TEST3', type: 'C17', t: NOW - 30, live: true, why: ['military'] },
        { hex: 'c0ffee', flight: 'RARE1', type: 'AN2', t: NOW - 3000, live: false, why: ['rare', 'first'] }] };
/* the FAA (wasm1090-extras' SWIM bridge): TEST3's flight plan, ARR1 confirmed by the tower, and a departure the receiver never heard */
const flights = { t: NOW, src: 'FAA SWIM',
    flights: [['TEST3', 'a00003', 'C17', 'KTIK', 'KDOV', NOW - 1800, 1, NOW + 7200, 0, '', '', 'KWRI'], ['OFF1', 'e00004', 'B738', 'KOKC', 'KTUL', NOW - 1800, 1, NOW + 600, 0, '', '', ''],
        ['ONR1', 'e00006', 'B738', 'KOKC', 'KTUL', NOW - 1800, 1, NOW + 600, 0, '', '', '', 0, 6],
        ['EMG1', 'f00009', 'A320', 'KDFW', 'KMCI', NOW - 1800, 1, NOW + 3000, 0, '', '', ''],
        ['EXP1', 'b00011', 'PC12', 'KAMA', 'KSWO', NOW - 3600, 1, NOW + 900, 0, '', '', ''], ['EXP2', '', 'C182', 'KICT', 'KSWO', NOW - 600, 1, NOW + 1500, 2, '', '', ''],
        ['SWD1', 'd00001', 'C172', 'KSWO', 'KOKC', NOW - 120, 1, NOW + 1800, 0, '', '', ''],
        ['EXP3', '', 'SR22', 'KADM', 'KSWO', 0, 0, NOW + 1500, 0, '', '', '', NOW + 900], ['ARR1', 'b00001', 'C172', 'KOKC', 'KSWO', NOW - 3000, 1, NOW - 530, 1, '', '35']],
    airports: [['KSWO', 'C', NOW - 600, 'SWO ATIS INFO C 0553Z. 17008KT 3SM BR OVC008 A3001. RWY 17 IN USE.', '17 1800', 'Arr 17  Dep 17  rates 12/12  IMC']],
    events: [['KSWO', 'D', 'DEP9', 'b00009', 'BE58', '17', NOW - 300, 'KTUL', 'TDES'], ['KOKC', 'D', 'DEP1', '', '', '', NOW - 400, 'KDFW', 'FDPS'], ['KJFK', 'A', 'FAR1', '', 'B738', '4L', NOW - 300, 'KORD', 'TDES']],
    /* cleared to depart: CLR1 is waiting; DEP9 has gone */
    cleared: [['KSWO', 'CLR1', 'C172', 'KOKC', NOW - 120, 'A3', 'no SID'], ['KSWO', 'DEP9', 'BE58', 'KTUL', NOW - 900, '', '']] };
/* FAA airport status and TFRs (wasm1090-extras' faa.py) */
const box = (lat, lon, d) => [lat + d, lon - d, lat + d, lon + d, lat - d, lon + d, lat - d, lon - d];
const faaJson = { t: NOW,
    delays: [['KSWO', 'G', 'Ground delay program, average 45 minutes: low ceilings'], ['KSWO', 'N', 'AD AP CLSD TO NON SKED TRANSIENT GA ACFT'], ['KOKC', 'S', 'Ground stop until 5:30 pm CST: thunderstorms']],
    tfrs: [['6/1111', 'VIP', 'Near Stillwater, OK', NOW - 3600, NOW + 3600, 0, 4999, 1, 'TEMPORARY FLIGHT RESTRICTIONS', box(RX.lat + 0.9, RX.lon - 0.3, 0.05)],
        ['6/2222', 'SECURITY', 'Later, OK', NOW + 7200, NOW + 9000, 0, 3000, 0, '', box(RX.lat - 0.9, RX.lon, 0.05)]] };
const histFile = (pre) => ({ days: 30, aircraft: Object.fromEntries(['a00000', 'a00001', 'a00002', 'a00003', 'a00004', 'a00005', 'a00006', 'a00007', 'a00008', 'a00009', 'a0000a', 'a0000b', 'f00001', 'f00002', 'f00009']
    .filter((h) => h.startsWith(pre)).map((h) => [h, [[NOW - 60, NOW, 'TEST', '', ''], [NOW - 86400, NOW - 82800, 'TEST', 'KOKC', 'KSWO']]])) });
const compare = { source: 'TestAgg', t: NOW, radius_nm: 100, aggregator: 15, here: 12, only_here: 0,
    missing: [['d00001', 'GONE1', RX.lat + 0.3, RX.lon - 0.3, 9000, 90, 200], ['d00002', 'GONE2', RX.lat - 0.3, RX.lon + 0.2, 4000, 270, 180], ['d00003', '', RX.lat + 0.1, RX.lon + 0.4, 12000, 45, 300]] };

async function run() {
    const W = 1280, H = 800;
    let X;
    const queue = [], stored = [], pages = [];
    let tick = 0;
    const str = (p, n) => Buffer.from(new Uint8Array(X.memory.buffer, p, n)).toString('latin1');
    const cstr = (p) => { const m = new Uint8Array(X.memory.buffer); let e = p; while (m[e]) e++; return Buffer.from(m.subarray(p, e)).toString('latin1'); };
    const env = { fetch(id, p, n) { queue.push([id, str(p, n)]); }, post() {}, log() {}, cursor() {}, open() {}, store(p, n) { stored.push(str(p, n)); }, page(k, p, n) { pages.push([k, str(p, n)]); } };
    ({ instance: { exports: X } } = await WebAssembly.instantiate(fs.readFileSync(path.join(html, 'plotter.wasm')), { env }));
    const deliver = (id, body, status = 200) => {
        if (body == null) { X.fetched(id, 0, 0, status); return; }
        const b = Buffer.from(body), q = X.alloc(b.length);
        new Uint8Array(X.memory.buffer, q, b.length).set(b);
        X.fetched(id, q, b.length, status);
    };
    const served = [];
    let surface = { t: NOW, src: 'test', airports: {} };   /* extras/surface.json, the FAA's surface radar: filled in below */
    let tracks = { t: NOW, src: 'test', tais: [], tfms: [] };   /* extras/tracks.json, FAA approach radar and TFMS: below */
    const pump = () => {
        while (queue.length) {
            const [id, url] = queue.shift();
            served.push(url);
            if (url === 'basemap.bin' || url === 'aero.bin' || url === 'obstacles.bin') deliver(id, fs.readFileSync(path.join(html, url)));
            else if (url === 'data/receiver.json') deliver(id, JSON.stringify({ refresh: 1000, lat: RX.lat, lon: RX.lon }));
            else if (url === 'data/aircraft.json') deliver(id, aircraftJson(tick));
            else if (url === 'chunks/chunks.json') deliver(id, JSON.stringify({ chunks: ['chunk_' + (NOW * 1000) + '.gz'] }));
            else if (url === 'chunks/chunk_' + (NOW * 1000) + '.gz') deliver(id, JSON.stringify({ files: Array.from({ length: 120 }, (_, k) => snap(k)) }));
            else if (url === 'extras/range.json') deliver(id, JSON.stringify(range));
            else if (url === 'extras/seen.json') deliver(id, JSON.stringify(seen));
            else if (url === 'extras/compare.json') deliver(id, JSON.stringify(compare));
            else if (url === 'extras/flights.json') deliver(id, JSON.stringify(flights));
            else if (url === 'extras/faa.json') deliver(id, JSON.stringify(faaJson));
            else if (url === 'extras/tracks.json') deliver(id, JSON.stringify(tracks));
            else if (url === 'extras/surface.json') deliver(id, surface ? JSON.stringify(surface) : null, surface ? 200 : 404);
            else if (url === 'extras/routes/f0.json') deliver(id, JSON.stringify({ aircraft: { f00009: ['EMG1', 'KDFW.AKUNA7.BYP..OKM..KMCI',
                [['OLDFX', NOW - 3600], ['BYP', NOW + 600], ['OKM', NOW + 1500]],
                [['KDFW', 32.8968, -97.038], ['BYP', 33.9, -97.0], ['OKM', 35.67, -97.1], ['XYZ', 37.0, -96.0], ['KMCI', 39.2976, -94.7139]], { tracon: 'OKC', asg: 9000, sp: '17R', rules: 'IFR' }] } }));
            else if (url.startsWith('extras/routes/')) deliver(id, null, 404);
            else if (url.startsWith('extras/history/')) deliver(id, JSON.stringify(histFile(url.slice(15, 17))));
            else deliver(id, null, 404);
        }
    };
    const cfg = Buffer.from('basemap=basemap.bin\ndb=db-test\nchunks=chunks\naero=aero.bin\nobstacles=obstacles.bin\nsettings=v=4&dk=0&ls=0&ov=127&cl=1&hi=1\n');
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
    const click = (x, y) => { X.pointer(0, 1, x, y, 0); X.pointer(2, 1, x, y, 0); };
    const shot = () => fb().slice();
    const diff = (a, b) => { let n = 0; for (let i = 0; i < a.length; i++) if (a[i] !== b[i]) n++; return n; };
    step(6);

    // arrivals and departures: found in the history at KSWO, on the board, and in the info panel
    assert.ok(served.includes('aero.bin'), 'asks for aero.bin');
    assert.ok(+sv('ev') >= 2, 'arrival and departure found: ' + state());
    const evs = sv('evs').split(',');
    assert.ok(served.includes('extras/flights.json'), 'asks for the FAA data');
    assert.ok(/^2\/9$/.test(sv('swim')), 'nine FAA flight plans: ' + sv('swim'));
    assert.ok(sv('div') === 'TEST3', 'TEST3 is diverting: ' + sv('div'));
    assert.ok(evs.includes('ARR1:A35@KSWO*'), 'ARR1 landed on 35 (confirmed by the FAA): ' + sv('evs'));
    assert.ok(evs.includes('DEP9:D17@KSWO*'), 'a departure only the FAA reported: ' + sv('evs'));
    assert.ok(evs.includes('DEP1:D@KOKC*') && !evs.includes('DEP1:D17@KSWO'), 'the FAA says DEP1 left from KOKC, not KSWO: ' + sv('evs'));
    assert.ok(!evs.some((e) => e.startsWith('FAR1')), 'airports far from the receiver are left out: ' + sv('evs'));
    assert.ok(evs.includes('DEP2:D17@KSWO'), 'a departure first heard 2.5 nm out and 2,600 ft up: ' + sv('evs'));
    assert.ok(evs.includes('PAR1:A17R@KOKC'), 'PAR1 on final for 17R, not the parallel 17L: ' + sv('evs'));
    assert.ok(evs.includes('PAR2:D35L@KOKC'), 'PAR2 took off from 35L, not the parallel 35R: ' + sv('evs'));
    assert.ok(!evs.some((e) => e.startsWith('LVL1')), 'a level aircraft with 25 ft jitter is not an arrival: ' + sv('evs'));
    X.key(68, 0); X.frame(t += 16);   /* D: the board */
    assert.strictEqual(sv('board').split('/')[0], '1', 'board open');
    assert.ok(+sv('board').split('/')[1] >= 2, 'board rows: ' + sv('board'));

    // choosing an airport: typing searches by name or code, Enter pins, the pin is saved and in the link
    const type = (txt) => { for (const c of txt) X.key(c.toUpperCase().charCodeAt(0), c.charCodeAt(0)); X.frame(t += 16); };
    type('stillw');
    assert.strictEqual(sv('bq'), 'STILLW', 'typed into the board: ' + state());
    assert.ok(/^KSWO@/.test(sv('bh')), 'Stillwater found by name: ' + sv('bh'));
    X.key(8, 0); X.key(8, 0); X.key(8, 0); X.key(8, 0); X.key(8, 0); X.key(8, 0); X.frame(t += 16);
    assert.strictEqual(sv('bq'), '', 'Backspace deletes');
    type('okc');
    assert.ok(/^KOKC@/.test(sv('bh')), 'OKC finds KOKC first: ' + sv('bh'));
    X.key(27, 0); X.frame(t += 16);
    assert.strictEqual(sv('bq'), '', 'Esc clears the search');
    assert.strictEqual(sv('board').split('/')[0], '1', 'and keeps the board open');
    type('swo'); X.key(13, 0); X.frame(t += 16);
    assert.strictEqual(sv('pin'), 'KSWO', 'Enter pins it: ' + state());
    assert.strictEqual(sv('due'), '1', 'EXP1 arriving next; EXP2 cancelled, EXP3 not airborne: ' + state());
    assert.strictEqual(sv('atis'), '1:KSWO/C/rvr/cfg', 'the ATIS, a low runway visual range and the TFMS runway configuration: ' + state());
    assert.strictEqual(sv('edct'), 'EXP3', 'a TFMS controlled departure time for a flight still on the ground: ' + state());
    assert.strictEqual(sv('bh').split(',').length, 1, 'only the pinned airport: ' + sv('bh'));
    assert.ok(+sv('board').split('/')[1] >= 2, 'its movements listed: ' + sv('board'));
    assert.ok(/&ba=KSWO/.test(stored.at(-1)), 'pin saved: ' + stored.at(-1));
    {   // the list and map kept to the pinned airport's arrivals, departures or both
        const btn = (i) => sv('lab').split(',')[i].split('@').map(Number);
        assert.strictEqual(sv('lab').split(',').length, 4, 'List: Arrivals, Departures, Both, Off: ' + sv('lab'));
        click(...btn(1)); X.frame(t += 16);
        assert.ok(/^2:KSWO:/.test(sv('laf')) && sv('laf').split(':')[2].split(',').includes('SWD1'), 'departures: ' + sv('laf'));
        assert.ok(!sv('laf').split(':')[2].split(',').includes('EXP1'), 'arrivals left out: ' + sv('laf'));
        assert.ok(/&lad=2/.test(stored.at(-1)), 'saved: ' + stored.at(-1));
        click(...btn(0)); X.frame(t += 16);
        assert.ok(/^1:KSWO:/.test(sv('laf')) && !sv('laf').split(':')[2].split(',').includes('SWD1'), 'arrivals: ' + sv('laf'));
        click(...btn(2)); X.frame(t += 16);
        assert.ok(sv('laf').split(':')[2].split(',').includes('SWD1'), 'both: ' + sv('laf'));
        click(...btn(3)); X.frame(t += 16);
        assert.ok(/^0:-:/.test(sv('laf')), 'off: ' + sv('laf'));
    }
    X.frame(t += 1200);
    assert.ok(/&airport=KSWO/.test(pages.filter(([k]) => k === 0).at(-1)[1]), 'pin in the page link: ' + JSON.stringify(pages.at(-1)));
    type('l');   /* letters search, they do not toggle labels */
    assert.strictEqual(sv('bq'), 'L');
    X.key(27, 0); X.frame(t += 16);
    const hy = +sv('bh').split('@')[1];
    const [bx0] = [W - 470];
    click(bx0 + 100, hy); X.frame(t += 16);
    assert.strictEqual(sv('pin'), '', 'clicking the pinned heading unpins: ' + state());
    assert.ok(/^KOKC@\d+,KSWO@/.test(sv('bh')), 'the busiest airports again: ' + sv('bh'));
    click(bx0 + 100, +sv('bh').split(',')[1].split('@')[1]); X.frame(t += 16);
    assert.strictEqual(sv('pin'), 'KSWO', 'clicking a heading pins it: ' + sv('pin'));
    X.key(27, 0); X.frame(t += 16);
    assert.strictEqual(sv('pin'), '', 'Esc unpins');
    X.key(27, 0); X.frame(t += 16);
    assert.strictEqual(sv('board').split('/')[0], '0', 'Esc again closes the board');

    // range by altitude band: extras/range.json is asked for and drawn in three colours
    assert.ok(served.includes('extras/range.json'), 'asks for range.json');
    assert.strictEqual(sv('bands'), '1/180', 'bands from the server: ' + sv('bands'));
    for (let i = 0; i < 3; i++) X.wheel(W / 2, H / 2, 300);
    X.key(72, 0); X.frame(t += 16);
    const green = count((r, g, b) => g > 140 && g - r > 50 && g - b > 30);
    assert.ok(green > 150, 'the 10-25k band drawn in green: ' + green);

    // the aggregator comparison: three aircraft only the aggregator sees, as hollow grey chevrons
    assert.ok(served.includes('extras/compare.json'), 'asks for compare.json');
    assert.strictEqual(sv('agg'), '3', 'aggregator aircraft: ' + state());

    // obstacles: asked for at zoom 7 and over
    for (let i = 0; i < 6; i++) X.wheel(W / 2, H / 2, -300);
    X.frame(t += 16); pump(); X.frame(t += 16);
    assert.ok(served.includes('obstacles.bin'), 'asks for obstacles.bin at zoom ' + sv('z'));
    assert.ok(+sv('obst') > 1000, 'obstacles loaded: ' + sv('obst'));

    // statistics panel, "Seen today" tab: seen.json, interesting aircraft
    X.key(83, 0); step(1);
    assert.ok(served.includes('extras/seen.json'), 'asks for seen.json');
    assert.strictEqual(sv('seen'), '321', 'aircraft seen today from the server: ' + sv('seen'));
    const [tx0, tx1, ty1] = sv('tab').split(',').map(Number);
    assert.ok(tx1 > tx0, 'tab drawn: ' + sv('tab'));
    const s0 = shot();
    click((tx0 + tx1) / 2, ty1 - 4); X.frame(t += 16);
    assert.strictEqual(sv('stab'), '1', 'Seen today tab: ' + state());
    assert.ok(diff(s0, shot()) > 2000, 'panel changes to the list');
    { const [a0, a1, b1] = sv('tab').split(',').map(Number); click((a0 + a1) / 2, b1 - 4); X.frame(t += 16); }
    assert.strictEqual(sv('stab'), '0', 'back to statistics: ' + sv('tab'));
    X.key(83, 0); X.frame(t += 16);

    // interesting: TEST3 is military by the server's list, and the info panel says so
    for (let i = 0; i < 6; i++) X.wheel(W / 2, H / 2, 300);
    X.key(72, 0); X.frame(t += 16);
    // grouping: the twelve TEST aircraft are close together, so zoomed out they are one group
    for (let i = 0; i < 4; i++) X.wheel(W / 2, H / 2, 300);
    X.frame(t += 16);
    assert.ok(+sv('z') < 6.5, 'zoomed out: ' + sv('z'));
    assert.ok(+sv('clusters') >= 1, 'aircraft grouped: ' + state());
    for (let i = 0; i < 4; i++) X.wheel(W / 2, H / 2, -300);
    X.frame(t += 16);
    assert.strictEqual(sv('clusters'), '0', 'not grouped closer in: ' + state());

    // profile: selecting an aircraft with history draws its altitude chart; a click there starts replay
    X.key(78, 0); X.frame(t += 16);
    const sel = sv('sel');
    assert.ok(/^a0000/.test(sel), 'selected: ' + state());
    if (sel === 'a00003') assert.ok(/Interesting:?\s+military/i.test(info()), 'interesting line:\n' + info());
    step(60);   /* a minute of live positions */
    assert.strictEqual(sv('hold'), '', 'not holding after a minute: ' + sv('hold'));
    const [px0, py0, px1, py1] = sv('pf').split(',').map(Number);
    assert.ok(px1 > px0 + 100 && py1 > py0 + 30, 'profile drawn: ' + sv('pf'));
    click(px0 + (px1 - px0) * 0.3, (py0 + py1) / 2); X.frame(t += 16);
    assert.strictEqual(sv('rp'), '1', 'clicking the profile starts replay at that time: ' + state());
    X.key(82, 0); X.frame(t += 16);
    X.key(27, 0); X.frame(t += 16);

    // the arrival's info panel names the runway (selected from the history during replay)
    X.key(82, 0); X.frame(t += 16);
    assert.ok(/ap=\d+\/\d+/.test(state()), 'airports indexed');
    X.key(82, 0); X.frame(t += 16);

    // saved settings carry the new options
    assert.ok(/&v=6/.test(stored.at(-1)) && /&hi=1/.test(stored.at(-1)) && /&cl=1/.test(stored.at(-1)), 'settings: ' + stored.at(-1));
    const used = X.memory.buffer.byteLength / 1048576;
    // holding: HOLD1 has flown circles for over three minutes; the straight-flying aircraft have not
    step(130);
    assert.strictEqual(sv('hold'), 'HOLD1', 'HOLD1 is holding: ' + sv('hold'));

    // a go-around: GA1 came down final and climbed away without landing; not an arrival, nor a departure
    const evs2 = sv('evs').split(',');
    assert.ok(evs2.includes('GA1:G35@KSWO'), 'GA1 went around on 35: ' + sv('evs'));
    assert.ok(!evs2.some((e) => /^GA1:[AD]/.test(e)), 'and is neither an arrival nor a departure: ' + sv('evs'));

    // the FAA's delays and TFRs; aircraft in or heading into the TFR in force
    later.on = true;
    step(3);
    assert.ok(served.includes('extras/faa.json'), 'asks for faa.json');
    assert.strictEqual(sv('faa'), '2/3/2', 'three delays and two TFRs: ' + sv('faa'));
    assert.strictEqual(sv('tfr'), 'TFR1:2,TFR2:1', 'TFR1 inside, TFR2 heading in, TFR3 above it: ' + sv('tfr'));
    assert.strictEqual(sv('odd'), 'OFF1:o,LOW1:l', 'OFF1 off its filed route, ONR1 6 nm from its filed route line (the service), LOW1 low far from a long runway: ' + sv('odd'));
    assert.strictEqual(sv('em'), 'EMG1>KSWO', 'EMG1 pointed at the nearest long runway: ' + sv('em'));

    // clicking a TFR opens its details in the side panel; Esc closes them
    {
        const xy = (lat, lon) => Array.from(new Float32Array(X.memory.buffer, X.screen_xy(lat, lon), 2));
        { const [zx, zy] = xy(RX.lat + 0.9, RX.lon - 0.3); for (let i = 0; i < 4; i++) X.wheel(zx, zy, -300); X.frame(t += 16); }   /* zoom in on it */
        const [cx, cy] = xy(RX.lat + 0.9 + 0.035, RX.lon - 0.3 - 0.04);   /* inside the TFR, away from its aircraft */
        assert.ok(cx > 0 && cx < W && cy > 0 && cy < H, 'TFR on screen: ' + cx + ',' + cy);
        click(cx, cy); X.frame(t += 16);
        assert.strictEqual(sv('fp'), '2:6/1111', 'the TFR clicked: ' + state());
        X.key(27, 0); X.frame(t += 16);
        assert.strictEqual(sv('fp'), '0:-', 'Esc closes it');
    }

    // a pinned airport: its delays, who is cleared to depart, and who is on final
    X.key(68, 0); X.frame(t += 16);
    type('swo'); X.key(13, 0); X.frame(t += 16);
    assert.strictEqual(sv('pin'), 'KSWO', 'pinned again: ' + state());
    assert.strictEqual(sv('dl'), '2', 'two delay lines: ' + state());
    assert.strictEqual(sv('clr'), '1', 'CLR1 cleared to depart, DEP9 gone: ' + state());
    assert.ok(/^35:FIN1,FIN2$/.test(sv('fin')), 'FIN1 then FIN2 on final for 35: ' + sv('fin'));
    X.key(27, 0); X.key(27, 0); X.frame(t += 16);

    {   // what the board page (board.html) reads: boardpage.h
        const q = (fn, s) => { const b = Buffer.from(s); new Uint8Array(X.memory.buffer, X.q_buf(), b.length).set(b); return fn(b.length); };
        const j = JSON.parse(cstr(q(X.board_json, 'SWO')));
        assert.strictEqual(j.ap.id, 'KSWO', 'SWO is KSWO: ' + JSON.stringify(j.ap));
        assert.strictEqual(j.ap.rw.length, 2, 'its two runways: ' + JSON.stringify(j.ap.rw));
        assert.ok(j.busy.some((b) => b[0] === 'KSWO'), 'KSWO among the busy airports: ' + JSON.stringify(j.busy));
        assert.ok(j.ev.some((e) => e[0] === 1 && e[1] === 'ARR1' && e[4] === '35' && e[6] === 1), 'ARR1 landed on 35, reported by the FAA: ' + JSON.stringify(j.ev));
        assert.ok(j.ev.some((e) => e[0] === 2 && e[1] === 'DEP2'), 'DEP2 departed: ' + JSON.stringify(j.ev));
        const flight = (hex) => (j.ac.find((a) => a[0] === hex) || [])[1];
        assert.ok(j.fin.length === 1 && j.fin[0][0] === '35' && j.fin[0][1].map((f) => flight(f[0])).join() === 'FIN1,FIN2', 'FIN1 then FIN2 on final for 35: ' + JSON.stringify(j.fin));
        assert.ok(j.ac.every((a) => a.length === 23), 'aircraft rows complete');
        const n = JSON.parse(cstr(q(X.ap_names, 'KSWO OKC NOPE')));
        assert.ok(/Stillwater/.test(n.KSWO[0]) && n.OKC && !n.NOPE, 'airport names: ' + JSON.stringify(n));
        const fin1 = j.fin[0][1][0][0];
        q((len) => X.select_hex(len, 1), fin1); X.frame(t += 16);
        assert.strictEqual(sv('sel'), fin1, 'select_hex selects FIN1: ' + sv('sel'));
        q((len) => X.select_hex(len, 0), ''); X.frame(t += 16);
        assert.strictEqual(sv('sel'), '-', 'and nothing');
        assert.ok(!/"ap"/.test(cstr(q(X.board_json, 'NOPE'))), 'no such airport');
        const nm = JSON.parse(cstr(q(X.ap_names, 'KMSP MMMX')));
        assert.strictEqual(nm.KMSP[0], 'Minneapolis-Saint Paul International Airport / Wold-Chamberlain Field', 'whole names: ' + nm.KMSP[0]);
        assert.strictEqual(nm.MMMX[0], 'Mexico City Benito Juarez', 'accents made plain letters');
        const okc = JSON.parse(cstr(q(X.board_json, 'KOKC')));
        assert.ok(okc.fin.length === 1 && okc.fin[0][0] === '17R', 'FIN3 on final for 17R, not the short 18 beside it: ' + JSON.stringify(okc.fin));

        // the FAA's surface radar: asked for once zoomed in, its aircraft drawn in teal and listed, unless heard here
        const { lat, lon } = j.ap;
        surface = { t: NOW, src: 'test', airports: { KSWO: [
            ['GND1', 'a0b0c1', 'B738', lat + 0.004, lon + 0.002, 1000, 12, 170, 'KSWO', 'KDFW', 0, 0.5],
            ['NOHEX', '', 'E170', lat - 0.004, lon - 0.003, 1000, 0, 90, 'KDAL', 'KSWO', 0, 1],
            ['FIN1', fin1, 'B738', lat + 0.01, lon, 1500, 140, 350, '', 'KSWO', 1, 0],   /* heard here: left out */
        ] } };
        X.view_to(lat, lon, 15); t += 30000; step(2);   /* asked for again within 30 s; then every 3 s while one is in view */
        assert.ok(served.includes('extras/surface.json'), 'asks for surface.json zoomed in');
        const k = JSON.parse(cstr(q(X.board_json, 'KSWO'))), faa = k.ac.filter((a) => a[22] === 'FAA');
        assert.deepStrictEqual(faa.map((a) => a[1]).sort(), ['GND1', 'NOHEX'], 'the two not heard here: ' + JSON.stringify(faa));
        const g = faa.find((a) => a[1] === 'GND1');
        assert.ok(g[0] === 'a0b0c1' && g[3] === 'B738' && g[7] === 'ground' && g[8] === 12 && g[11] === 2 && g[13] === 'KSWO - KDFW' && g[17] < 0.5 && g.length === 23, 'GND1: ' + JSON.stringify(g));
        assert.ok(k.ac.every((a) => a.length === 23), 'all rows complete');
        const teal = count((r, gg, b) => Math.abs(r - 70) < 12 && Math.abs(gg - 200) < 12 && Math.abs(b - 185) < 12);
        assert.ok(teal > 40, 'drawn in teal: ' + teal);
        q((len) => X.select_hex(len, 0), 'a0b0c1'); X.frame(t += 16);
        q((len) => X.select_hex(len, 0), ''); X.frame(t += 16);
        surface = { t: NOW, src: 'test', airports: {} };

        // FAA tracks of aircraft not heard here: approach radar (TAIS) outlined lime green, TFMS cyan; one heard here is left out
        const lime = () => count((r, gg, b) => Math.abs(r - 70) < 14 && Math.abs(gg - 235) < 14 && Math.abs(b - 40) < 14);
        const cyan = () => count((r, gg, b) => r < 14 && Math.abs(gg - 225) < 14 && b > 241);
        const lime0 = lime(), cyan0 = cyan();
        tracks = { t: NOW, src: 'test',
            tais: [['APP1', 'a0c0d1', 'C172', lat + 0.01, lon + 0.01, 3000, 100, 90, '', '', 1, '1200', 'OKC'],
                   ['FIN1', fin1, 'B738', lat + 0.01, lon, 1500, 140, 350, '', 'KSWO', 0, '4521', 'OKC']],
            tfms: [['TFM1', '', 'B738', lat - 0.01, lon - 0.01, 9000, 20, 270, 'KDFW', 'KSWO', 20]] };   /* slow: not moved out of view */
        t += 6000; step(2);
        assert.ok(served.includes('extras/tracks.json'), 'asks for tracks.json');
        assert.ok(lime() - lime0 > 15, 'TAIS outlined in lime green: ' + lime0 + ' -> ' + lime());
        assert.ok(cyan() - cyan0 > 15, 'TFMS outlined in cyan: ' + cyan0 + ' -> ' + cyan());
        tracks = { t: NOW, src: 'test', tais: [['FIN1', fin1, 'B738', lat + 0.01, lon, 1500, 140, 350, '', 'KSWO', 0, '4521', 'OKC']], tfms: [] };
        t += 6000; step(2);
        assert.ok(lime() - lime0 < 5, 'one heard here is not drawn: ' + lime0 + ' -> ' + lime());
        // one the surface radar has too: drawn by the surface radar only (teal), not again in lime
        surface = { t: NOW, src: 'test', airports: { KSWO: [['GND2', 'a0b0c2', 'A321', lat + 0.004, lon + 0.002, 1500, 160, 170, 'KSWO', 'KDFW', 1, 0.5]] } };
        tracks = { t: NOW, src: 'test', tais: [['GND2', 'a0b0c2', 'A321', lat - 0.006, lon - 0.004, 3000, 160, 170, 'KSWO', 'KDFW', 1, '4521', 'OKC']], tfms: [] };
        t += 2000; step(2);
        assert.ok(served.filter((u) => u === 'extras/surface.json').length > 1, 'surface.json asked for again');
        assert.ok(lime() - lime0 < 5, 'on the surface radar: not drawn again in lime: ' + lime0 + ' -> ' + lime());
        surface = { t: NOW, src: 'test', airports: {} };
        step(3);
        assert.ok(lime() - lime0 > 15, 'gone from the surface radar: drawn in lime: ' + lime0 + ' -> ' + lime());
        tracks = { t: NOW, src: 'test', tais: [], tfms: [] };
    }

    // an aircraft's earlier flights here, in the info panel; EMG1 is nearest the centre, and its panel helps
    X.key(72, 0); X.frame(t += 16);   /* home: centred on the receiver */
    X.key(78, 0); X.frame(t += 16); step(1);
    assert.strictEqual(sv('sel'), 'f00009', 'EMG1 selected: ' + sv('sel'));
    step(2);   /* its route file */
    assert.ok(served.includes('extras/routes/f0.json'), 'asks for its route file: ' + served.filter((u) => u.startsWith('extras/r')));
    {   // everything it sends, and its filed route and next fixes from the FAA
        const it = info();
        for (const re of [/Route  KDFW - KMCI   \(FAA\)/, /Filed  KDFW\.AKUNA7\.BYP\.\.OKM\.\.KMCI/, /Next  BYP \d\d:\d\dZ  OKM \d\d:\d\dZ/, /Approach OKC  assigned 9,000 ft  scratchpad 17R  IFR/,
                          /IAS 250 kt   TAS 400 kt   Mach 0\.620/, /Wind 270\u00b0 40 kt   OAT -20\u00b0C   TAT 2\u00b0C/,
                          /Heading 198\u00b0 mag, 202\u00b0 true   Roll 3\.5\u00b0/, /Selected  FMS 8,000   hdg 200\u00b0   QNH 1013\.2   AP LNAV/,
                          /ADS-B v2/, /NIC 8  NACp 10  SIL 3/, /By TIS-B: gs track/])
            assert.ok(re.test(it), re + ' in the info panel:\n' + it);
        assert.ok(!/OLDFX/.test(it), 'passed fixes are left out');
        assert.ok(/ frp=5@2 /.test(state()), 'its route on the map, on the leg after OKM: ' + state().match(/frp=\S+/));
    }
    assert.ok(/Nearest:\s+KSWO\s+\d+ nm at \d+\u00b0, 7,401 ft runway/.test(info()) && /Filed with the FAA:\s+KDFW - KMCI/.test(info()), 'emergency help:\n' + info());
    assert.ok(served.some((u) => u.startsWith('extras/history/')), 'asks for its history: ' + served.filter((u) => u.startsWith('extras/h')));
    assert.ok(/Seen here: 2 flights in 30 days/.test(info()) && /KOKC - KSWO/.test(info()), 'history in the info panel:\n' + info());

    {   // a click on them opens all of its flights in the flight log, in a new tab
        assert.ok(+sv('logy') > 0, 'where the line is: ' + sv('logy'));
        const was = pages.length;
        click(60, +sv('logy') + 6); X.frame(t += 16);
        assert.deepStrictEqual(pages.slice(was).filter((p) => p[0] === 4), [[4, 'log.html?ac=f00009&when=all']], 'the flight log: ' + JSON.stringify(pages.slice(was)));
        assert.strictEqual(sv('sel'), 'f00009', 'still selected');
    }

    // loitering: 30 minutes circling in one area, level, away from runways
    later.loiter = 0;
    for (let m = 0; m <= 32; m++) { later.loiter = m; t += 61000; tick++; X.frame(t); pump(); X.frame(t + 1); }
    assert.ok(/^LOIT1:3\d$/.test(sv('loit')), 'LOIT1 loitering half an hour: ' + sv('loit'));
    {   // embed=1, board.html's surface map: one row of buttons (zoom only), no list, the page link left alone
        const pages2 = [], stored2 = [];
        let Y;
        const env2 = { ...env, fetch() {}, store(p, n) { stored2.push(n); }, page(k, p, n) { pages2.push(k); } };
        ({ instance: { exports: Y } } = await WebAssembly.instantiate(fs.readFileSync(path.join(html, 'plotter.wasm')), { env: env2 }));
        const c2 = Buffer.from('basemap=basemap.bin\nsettings=ls=1&v=5\nembed=1\nlat=36.16\nlon=-97.08\nzoom=15\n');
        new Uint8Array(Y.memory.buffer, Y.config_buf(), c2.length).set(c2);
        Y.init(c2.length); Y.resize(900, 600, 1);
        for (let i = 0; i < 5; i++) Y.frame(1000 + i * 1100);
        const lay = Array.from(new Float32Array(Y.memory.buffer, Y.layout_debug(), 8));
        assert.ok(lay[5] < 45, 'one row of buttons: ' + lay);
        const s2 = (() => { const m = new Uint8Array(Y.memory.buffer), p = Y.state_debug(); let e = p; while (m[e]) e++; return Buffer.from(m.subarray(p, e)).toString('latin1'); })();
        assert.ok(/ zoombtn=1 /.test(s2) && / listed=0 /.test(s2) && / board=0\//.test(s2), 'zoom buttons, no list, no board: ' + s2);
        assert.ok(!pages2.includes(0), 'the page link is not written');
    }
    console.log(`plotter insights tests passed (${sv('ev')} airport events, ${sv('obst')} obstacles, memory ${used.toFixed(1)} MB)`);
}

run().catch((e) => { console.error(e); process.exit(1); });
