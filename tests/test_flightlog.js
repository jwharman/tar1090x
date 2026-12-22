#!/usr/bin/env node
// Tests for the flight log page (html/flightlog.js): periods, links, requests and rows.
//   node tests/test_flightlog.js
'use strict';
const assert = require('assert'), fs = require('fs'), path = require('path');
process.env.TZ = 'America/Chicago';
const read = (f) => fs.readFileSync(path.join(__dirname, '..', 'html', f), 'utf8').replace("'use strict';", '');
const P = new Function(read('airlines.js') + read('flightlog.js') + ';return { airlineCode, period, linkTo, readQuery, apiUrl, flightRow, moveRow, dayChart, set: (x, u) => { q = x; utc = u; } }')();

assert.deepStrictEqual(['Delta', 'american', 'AAL', 'dal', 'AAL12', 'southw', 'QQQ', 'United'].map(P.airlineCode), ['DAL', 'AAL', 'AAL', 'DAL', 'AAL12', 'SWA', 'QQQ', 'UAL']);

// 9 March 2026, 12:00 in Chicago: the day after the clocks went forward (8 March has 23 hours)
const now = Date.UTC(2026, 2, 9, 17) / 1000, z = (d, h) => Date.UTC(2026, 2, d, h) / 1000;
assert.deepStrictEqual(P.period('today', '', '', now, false), [z(9, 5), 0]);
assert.deepStrictEqual(P.period('yesterday', '', '', now, false), [z(8, 6), z(9, 5)]);
assert.deepStrictEqual(P.period('yesterday', '', '', now, true), [z(8, 0), z(9, 0)]);
assert.deepStrictEqual(P.period('7', '', '', now, true), [z(3, 0), 0]);
assert.deepStrictEqual(P.period('month', '', '', now, true), [z(1, 0), 0]);
assert.deepStrictEqual(P.period('dates', '2026-03-02', '2026-03-03', now, true), [z(2, 0), z(4, 0)], 'the last day is included');
assert.deepStrictEqual(P.period('all', '', '', now, true), [0, 0]);

let q = P.readQuery('?view=moves&ap=KDFW&rwy=17C&when=yesterday&why=rare&junk=1');
assert.ok(q.view === 'moves' && q.rwy === '17C' && q.why === '' && !('junk' in q));
assert.strictEqual(P.linkTo(q, { rwy: '' }), 'log.html?view=moves&ap=KDFW&when=yesterday');
assert.strictEqual(P.apiUrl(q, now, true, 0), `extras/log?view=moves&ap=KDFW&rwy=17C&from=${z(8, 0)}&to=${z(9, 0)}&stats=1&tz=0`);
assert.ok(P.apiUrl(q, now, false, 100).endsWith('&offset=100') && /&tz=300$/.test(P.apiUrl(q, now, false, 0)));
q = P.readQuery('');
assert.ok(q.view === 'flights' && q.when === '7');

// what the radio says is shown as text
P.set(q, true);
let h = P.flightRow({ hex: 'a00001', cs: 'AAL12', reg: 'N1<b>', type: 'B738', dep: 'KDFW', arr: '', t0: z(9, 1), t1: z(9, 3), lo: 0, hi: 35000, gs: 450, nm: 3.2, sq: '7700', why: 'emergency,rare', off: z(9, 0) + 60, offrwy: '17R', on: 0, onrwy: '' });
assert.ok(h.includes('01:00') && h.includes('2 h 00 min') && h.includes('FL350') && h.includes('squawk 7700') && h.includes('N1&lt;b&gt;') && !h.includes('<b>&lt') && h.includes('off 00:01 runway'), h);
h = P.moveRow({ t: z(9, 4), ap: 'KDFW', kind: 'A', cs: 'DAL1', hex: '', reg: '', type: '', rwy: '', other: 'KATL', src: 'SMES' });
assert.ok(h.includes('Landed') && h.includes(`board.html?airport=KDFW&amp;t=${z(9, 4) - 60}`) && h.includes('KATL') && h.includes('log.html?ap=KATL'), h);
h = P.dayChart([[20500, 5], [20503, 10]]);
assert.strictEqual((h.match(/<title>/g) || []).length, 4, 'empty days are drawn too');
console.log('flight log page tests passed');
