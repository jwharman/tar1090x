#!/usr/bin/env node
// Tests for the airport board's replay: the page's view of the flight log at a time
// (html/board.js), and the module showing positions from history chunks handed to it.
//   node tests/test_board_replay.js     (after wasm/build.sh)
'use strict';
const assert = require('assert'), fs = require('fs'), path = require('path');
process.env.TZ = 'America/Chicago';
const html = path.join(__dirname, '..', 'html');
const src = fs.readFileSync(path.join(html, 'board.js'), 'utf8').replace("'use strict';", '');
// the page without its start, and without a document
const page = new Function('document', 'location', 'localStorage', src.slice(0, src.indexOf('// ---- start ----')).replace(/^\$\('.*$/gm, (l) => (l.endsWith('{') ? '({}).x = () => {' : ''))
    .replace(/^for \(const b of document[\s\S]*?^}/m, '').replace(/^document\.addEventListener[\s\S]*?^}\);/m, '').replace(/^\$\('#pick'\).*$/m, '')
    + ';return { st, replayView, chunksFor, chunkNames, chunkTimes, dayOf, localInput, buildBoards, timeCell, set: (l) => { LIVE = l; } }')({}, {}, { getItem() {} });
const { st } = page;

const T = 1_800_000_000, H = 3600, A = (l, t) => JSON.stringify([l, t, `KDFW INFO ${l}. LDG RWY 17C`]);
const log = { ap: 'KDFW', since: T - 9 * H, since_info: T - 5 * H, types: { B738: 'BOEING 737-800' }, rows: [
    [T - 13 * H, 'A', 'OLD1', 'a0', '', 'B738', '17C', 'KTUL', 'SMES'],   // too long ago
    [T - 6 * H, 'A', 'AAL6', 'a6', 'N6', 'B738', '17C', 'KTUL', 'SMES'],  // landed, still here
    [T - 1200, 'D', 'AAL2', 'a2', 'N2', 'B738', '18L', 'KORD', 'FDPS'],
    [T - 600, 'G', 'AAL3', 'a3', 'N3', 'B738', '17C', '', 'ADS-B'],
    [T - 300, 'A', 'AAL1', 'a1', 'N1', 'B738', '17C', 'KTUL', 'SMES'],
    [T + 300, 'A', 'AAL3', 'a3', 'N3', 'B738', '17L', 'KSAT', 'SMES'],
    [T + 900, 'D', 'AAL1', 'a1', 'N1', 'B738', '', 'KMIA', 'FDPS'],
    [T + 6 * H, 'A', 'FAR1', 'a9', '', '', '', '', 'SMES'],              // too far ahead
], info: [[T - 9000, 'atis', A('B', T - 9000)], [T - 2 * H + 60, 'atis', A('C', T - 2 * H)], [T + 60, 'atis', A('D', T)],
    [T - 5 * H, 'cfg', 'Arr 17C  Dep 18L'], [T - 60, 'cfg', ''], [T - 4 * H, 'faa', '[["G","Ground delay program"]]']] };
let v = page.replayView(log, T);
assert.deepStrictEqual(v.FL.events.map((e) => e[2]), ['AAL6', 'AAL2', 'AAL1']);
assert.deepStrictEqual(v.FL.later.map((e) => e[2]), ['AAL3', 'AAL1']);
assert.deepStrictEqual(v.FL.around.map((e) => e[2]), ['AAL3']);
assert.deepStrictEqual(v.FL.airports, [['KDFW', 'C', T - 2 * H, 'KDFW INFO C. LDG RWY 17C', '', '']], 'the ATIS of that time; the configuration had ended');
assert.deepStrictEqual(v.FAA, { delays: [['KDFW', 'G', 'Ground delay program']] });
v = page.replayView(log, T - 2 * H);
assert.ok(v.FL.airports[0][1] === 'B' && v.FL.airports[0][5] === 'Arr 17C  Dep 18L' && v.FL.around.length === 0, 'two hours earlier');
v = page.replayView(log, T - 6 * H);
assert.ok(v.FAA === null && !v.FL.airports.length, 'before any of it was kept: not known, not "no delays"');
assert.strictEqual(page.replayView({ ...log, info: log.info.slice(0, 1) }, T + H).FL.airports.length, 0, 'an ATIS over 3 hours old is not shown');
assert.strictEqual(page.replayView(null, T).FL, null);

// the boards at T: who has gone and landed, and who is to come at the time they did
const boardsAt = (t, B) => {
    st.id = 'KDFW'; st.rep = { t, data: log }; st.B = { now: t, ev: [], ...B };
    Object.assign(st, page.replayView(log, t));
    const b = page.buildBoards({ id: 'KDFW', lat: 32.9, lon: -97, elev: 607, rw: [['17C', '35C', 32.92, -97.03, 32.88, -97.03, 13400, 150]] });
    return { b, dep: (cs) => b.allDeps.find((r) => r.cs === cs), arr: (cs) => b.allArrs.find((r) => r.cs === cs) };
};
let x = boardsAt(T);
assert.ok(x.dep('AAL2').status.past && x.dep('AAL2').act === T - 1200 && x.arr('AAL1').act === T - 300 && x.arr('AAL1').reg === 'N1');
assert.ok(!x.dep('AAL1').act && x.dep('AAL1').when === T + 900 && x.dep('AAL1').status.text === 'Departing soon' && page.timeCell(x.dep('AAL1'), 'D', T).includes('leaves'), JSON.stringify(x.dep('AAL1')));
assert.ok(x.arr('AAL3').status.text === 'Go-around' && x.arr('AAL3').when === T + 300, JSON.stringify(x.arr('AAL3')));
assert.deepStrictEqual(x.b.parked.map((r) => r.cs), ['AAL1', 'AAL6'], 'landed and not gone yet');
x = boardsAt(T + 1000);
assert.ok(x.dep('AAL1').status.past && x.arr('AAL3').act === T + 300 && !x.arr('AAL3').ga, 'a quarter hour on: it left, and the one that went around landed');
assert.ok(!x.b.parked.some((r) => r.cs === 'AAL1'));
// what the receiver saw fills in what the log lacks, and nothing of it before its time
x = boardsAt(T, { ev: [[2, 'N5', 'a5', 'C172', '17C', T - 60, 0], [1, 'N4', 'a4', 'C172', '17C', T + 60, 0], [1, 'AAL3', 'a3', 'B738', '17L', T + 310, 0], [3, 'N7', 'a7', 'C172', '17C', T - 60, 0]] });
assert.ok(x.dep('N5').act === T - 60 && !x.arr('N4').act && x.arr('N4').when === T + 60 && x.arr('AAL3').when === T + 300 && !x.arr('N7'), JSON.stringify(x.b.allArrs));

// history chunks: the time each covers, and the ones wanted, the nearest first
const ch = page.chunkTimes(['chunk_1800000100000.gz', 'chunk_1800000000000.gz', 'chunk_1800090000000.gz', 'current_large.gz', 'x'], T + 90500);
assert.deepStrictEqual(ch, [[T - 600, T, 'chunk_1800000000000.gz'], [T, T + 100, 'chunk_1800000100000.gz'], [T + 89400, T + 90000, 'chunk_1800090000000.gz'], [T + 90000, T + 90500, 'current_large.gz']]);
assert.deepStrictEqual(page.chunksFor(ch, T + 50, 1200).map((c) => c[1] - T), [100, 0]);
assert.strictEqual(page.chunksFor(ch, T + 20000, 1200).length, 0);

// tar1090 keeps more than it has a map load when it opens (PTRACKS): the replay uses all of it
assert.deepStrictEqual(page.chunkNames({ chunks: ['b'], chunks_all: ['a', 'b'] }), ['a', 'b']);
assert.deepStrictEqual(page.chunkNames({ chunks: ['b'] }), ['b']);
assert.deepStrictEqual(page.chunkNames({}), []);

// days as the page shows them; 8 March 2026 has 23 hours in Chicago
const mar8 = Date.UTC(2026, 2, 8, 20) / 1000;
assert.deepStrictEqual(page.dayOf(mar8, false), [Date.UTC(2026, 2, 8, 6) / 1000, 23 * H]);
assert.deepStrictEqual(page.dayOf(mar8, true), [Date.UTC(2026, 2, 8) / 1000, 24 * H]);
assert.ok(page.localInput(mar8, false) === '2026-03-08T15:00' && page.localInput(mar8, true) === '2026-03-08T20:00');

// ---- the module --------------------------------------------------------------------------
(async () => {
    const RX = { lat: 36.1612, lon: -97.0857 }, NOW = 1700000000, PAST = NOW - 40 * H;   // KSWO, field 964 ft; replayed 40 hours back
    let X; const queue = [], pages = [];
    const str = (p, n) => Buffer.from(new Uint8Array(X.memory.buffer, p, n)).toString('latin1');
    const env = { fetch(id, p, n) { queue.push([id, str(p, n)]); }, post() {}, log() {}, cursor() {}, open() {}, store() {}, page(k, p, n) { pages.push([k, str(p, n)]); } };
    ({ instance: { exports: X } } = await WebAssembly.instantiate(fs.readFileSync(path.join(html, 'plotter.wasm')), { env }));
    const give = (body) => { const b = Buffer.from(body), q = X.alloc(b.length); new Uint8Array(X.memory.buffer, q, b.length).set(b); return [q, b.length]; };
    const asked = [];
    let tick = 0, t = 1000;
    const pump = () => {
        while (queue.length) {
            const [id, url] = queue.shift(); asked.push(url);
            const body = url === 'basemap.bin' || url === 'aero.bin' ? fs.readFileSync(path.join(html, url))
                : url === 'data/receiver.json' ? JSON.stringify({ refresh: 1000, lat: RX.lat, lon: RX.lon })
                    : url === 'data/aircraft.json' ? JSON.stringify({ now: NOW + tick, messages: 1, aircraft: [{ hex: 'b00001', flight: 'NOW1', alt_baro: 30000, gs: 400, track: 90, lat: 36.5, lon: -97 + tick / 1000, seen: 0, seen_pos: 0, messages: 5 }] }) : null;
            if (body == null) X.fetched(id, 0, 0, 404); else X.fetched(id, ...give(body), 200);
        }
    };
    const cfg = Buffer.from('basemap=basemap.bin\ndb=db-test\nchunks=chunks\naero=aero.bin\nsettings=lb=1&ov=4&v=6&hm=0\nembed=1\n');
    new Uint8Array(X.memory.buffer, X.config_buf(), cfg.length).set(cfg);
    X.init(cfg.length); X.resize(600, 500, 1); X.replay_at(PAST + 100);
    const step = (n = 1) => { for (let i = 0; i < n; i++) { t += 1100; tick++; X.frame(t); pump(); X.frame(t + 1); } };
    const query = (fn, s, ...more) => { const b = Buffer.from(s); new Uint8Array(X.memory.buffer, X.q_buf(), b.length).set(b); return fn(b.length, ...more); };
    const board = (at) => { X.replay_at(at); const p = query(X.board_json, 'KSWO'), m = new Uint8Array(X.memory.buffer); let e = p; while (m[e]) e++; return JSON.parse(Buffer.from(m.subarray(p, e)).toString('latin1')); };
    step(6);
    assert.ok(!asked.some((u) => u.startsWith('chunks/')), 'the page hands over the history');
    let j = board(PAST + 100);
    assert.ok(j.ap.id === 'KSWO' && j.now === PAST + 100 && !j.ac.length && !j.ev.length, 'nothing held yet, and nothing of now: ' + JSON.stringify(j).slice(0, 300));

    // b00001 (now NOW1) landed on 35 as ARR1 and took off from 35 an hour later as DEP1, 40 hours ago;
    // the chunks come newest first
    const chunk = (t0, n, row) => JSON.stringify({ files: Array.from({ length: n }, (_, k) => ({ now: t0 + k * 5, aircraft: [row(k)] })) });
    const land = chunk(PAST, 30, (k) => { const lat = 36.152 - 0.05 + k * 0.00278; return ['b00001', lat > 36.154 ? 'ground' : Math.round(964 + 1100 - k * 58), 120, 0, lat, -97.0866, 0, 'adsb', 'ARR1', 10]; });
    const leave = chunk(PAST + H, 30, (k) => ['b00001', k < 3 ? 'ground' : 1000 + k * 100, 140, 0, 36.1545 + k * 0.00324, -97.0866, 0, 'adsb', 'DEP1', 10]);
    X.replay_feed(...give(leave)); step(2);
    const held = X.replay_feed(...give(land)); step(2);
    assert.ok(held > 50, 'positions held: ' + held);
    j = board(PAST + 60);
    assert.ok(j.ac.length === 1 && j.ac[0][1] === 'ARR1' && j.ac[0][8] > 100 && j.ac[0][17] < 3, 'inbound under the callsign it had then: ' + JSON.stringify(j.ac));
    assert.deepStrictEqual(j.fin.map((f) => [f[0], f[1].length]), [['35', 1]], 'on final for 35');
    const ev = j.ev.map((e) => [e[0], e[1], e[4]]);
    assert.deepStrictEqual(ev, [[1, 'ARR1', '35'], [2, 'DEP1', '35']], 'its landing and the later departure, found in chunks out of order: ' + JSON.stringify(j.ev));
    assert.ok(j.ev[0][5] > PAST + 60, 'still to come at that moment');
    assert.strictEqual(board(PAST + H + 100).ac[0][1], 'DEP1');
    assert.strictEqual(board(PAST + 1800).ac.length, 0, 'not heard in between');
    board(PAST + 60); query(X.select_hex, 'b00001', 1); X.frame(t += 16);
    assert.ok(!pages.some((p) => p[1]), 'chosen by the page: not told back');
    // kept through the minutely clean-up, though older than the history setting
    X.replay_at(PAST + 60); step(70);
    assert.strictEqual(board(PAST + 60).ac.length, 1, 'still held');
    X.replay_clear();
    assert.strictEqual(board(PAST + 60).ac.length, 0, 'forgotten');
    assert.ok(X.replay_feed(...give(land)) > 20 && board(PAST + 60).ac.length === 1, 'and loaded again');
    assert.strictEqual(X.replay_feed(...give('{"files":[{"now":1,"aircraft":[[')) > 20, true, 'a broken chunk does no harm');
    console.log('board replay tests passed');
})().catch((e) => { console.error(e); process.exit(1); });
