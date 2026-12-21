#!/usr/bin/env node
// Tests for the airport board page (html/board.html): reading the ATIS.
//   node tests/test_board.js
'use strict';
const assert = require('assert'), fs = require('fs'), path = require('path');
const src = fs.readFileSync(path.join(__dirname, '..', 'html', 'board.js'), 'utf8');
const parseAtis = new Function(src.slice(src.indexOf('function parseAtis'), src.indexOf('// ---- building the boards')) + ';return parseAtis')();
const dfw = { rw: [['13L', '31R'], ['13R', '31L'], ['17C', '35C'], ['17L', '35R'], ['17R', '35L'], ['18L', '36R'], ['18R', '36L']] };

// An arrival and a departure ATIS come together, two spaces apart, with the same weather (KDFW, as the FAA sent it)
const both = 'DFW ARR INFO R 1553Z. 19009KT 10SM BKN006 BKN012 BKN023 17/16 A2997 (TWO NINER NINER SEVEN) RMK AO2 SLP144 T01670156. '
    + 'SIMUL APCH IN USE. LDG RWY 17C EXP LAHSO TWY B 10460 FT AVAIL, LDG RWY 18R EXP LAHSO TWY B 10100 FT AVL. RWY 18L CLSD. ...ADVS YOU HAVE INFO R.  '
    + 'DFW DEP INFO S 1553Z. 19009KT 10SM BKN006 BKN012 BKN023 17/16 A2997 (TWO NINER NINER SEVEN) RMK AO2 SLP144 T01670156. '
    + 'SIMUL PARL TRAFFIC DEPG RWYS 18R, 17R. RWY 18L CLSD. ...ADVS YOU HAVE INFO S.';
let w = parseAtis(both, dfw);
assert.deepStrictEqual(w.sky, [['BKN', 600, ''], ['BKN', 1200, ''], ['BKN', 2300, '']], 'each cloud layer once: ' + JSON.stringify(w.sky));
assert.strictEqual(w.ceil, 600); assert.strictEqual(w.cat, 'IFR'); assert.strictEqual(w.alt, '29.97'); assert.strictEqual(w.temp, 17);
assert.deepStrictEqual(w.arr.sort(), ['17C', '18R'], 'landing runways from the arrival ATIS');
assert.deepStrictEqual(w.dep.sort(), ['17R', '18R'], 'departure runways from the departure ATIS');
assert.deepStrictEqual(w.closed, ['18L']);

// one ATIS for both
w = parseAtis('OKC ATIS INFO B 0552Z. 23003KT 10SM FEW250 03/M04 A3021. LDG AND DEPG RWY 17R. ...ADVS YOU HAVE INFO B.', { rw: [['17R', '35L'], ['17L', '35R']] });
assert.deepStrictEqual(w.sky, [['FEW', 25000, '']]); assert.strictEqual(w.cat, 'VFR'); assert.strictEqual(w.temp, 3); assert.strictEqual(w.dew, -4);
assert.deepStrictEqual(w.arr, ['17R']); assert.deepStrictEqual(w.dep, ['17R']);

// TBFM's arrival sequence: lanes by runway in landing order; landed, unmetered and far-off flights left out
const seqSrc = src.slice(src.indexOf('const SEQ_BEFORE'), src.indexOf('function renderSequence'));
const sequence = new Function(seqSrc + ';return sequence')();
const T = 1_800_000_000, mt = (rwy, staR, etaR, delay) => ({ rwy, staR, etaR, delay, fix: 'BOOVE', flags: '' });
const lanes = sequence({ arrs: [
    { cs: 'AAL2', mt: mt('17C', T + 600, T + 540, 60) },
    { cs: 'AAL1', mt: mt('17C', T + 300, T + 300, 0) },
    { cs: 'ENY3', mt: mt('18R', 0, T + 900, null) },          // an estimate only
    { cs: 'SKW4', mt: mt('17C', T + 200, T + 200, 0), act: T - 30 },   // landed
    { cs: 'UAL5', mt: mt('17L', T + 3 * 3600, T + 3 * 3600, 0) },     // hours away
    { cs: 'DAL6' },                                          // not metered
] }, T);
assert.deepStrictEqual(lanes.map(([r, l]) => [r, l.map((f) => f.r.cs)]), [['17C', ['AAL1', 'AAL2']], ['18R', ['ENY3']]], JSON.stringify(lanes.map(([r, l]) => [r, l.map((f) => f.r.cs)])));


// the predicted runway and landing time, for an aircraft not yet lined up and not metered
const predSrc = src.slice(src.indexOf('const FINAL_NM'), src.indexOf('// runways in use: TFMS'));
const predictLanding = new Function(predSrc + ';return predictLanding')();
// two parallel north-south runways a mile apart, landing south: 17L on the east, 17R on the west
const nm = 1 / 60, par = { lat: 35, lon: -97, rw: [['17L', '35R', 35 + nm, -97 + 0.5 * nm / Math.cos(35 * Math.PI / 180), 35 - nm, -97 + 0.5 * nm / Math.cos(35 * Math.PI / 180), 9000, 150],
    ['17R', '35L', 35 + nm, -97 - 0.5 * nm / Math.cos(35 * Math.PI / 180), 35 - nm, -97 - 0.5 * nm / Math.cos(35 * Math.PI / 180), 9000, 150]] };
let p = predictLanding({ ex: 15, ey: 30, gs: 300 }, par, ['17L', '17R'], T);
assert.strictEqual(p.rwy, '17L', 'from the north-east: the east runway');
p = predictLanding({ ex: -15, ey: 30, gs: 300 }, par, ['17L', '17R'], T);
assert.strictEqual(p.rwy, '17R', 'from the north-west: the west runway');
p = predictLanding({ ex: 0, ey: -40, gs: 300 }, par, ['17L', '17R'], T);
assert.ok(p.nm > 60 && p.nm < 64, 'from the south it flies round to the north final: ' + p.nm);
const mins = (p.t - T) / 60; assert.ok(mins > 11 && mins < 17, 'about a quarter hour away: ' + mins);
p = predictLanding({ ex: 0.5, ey: 6, gs: 150 }, par, ['17L', '17R'], T);
assert.strictEqual(p.rwy, '17L'); assert.ok(Math.abs(p.nm - 5) < 0.2, 'on the line: straight in, ' + p.nm);
assert.strictEqual(predictLanding({ ex: 15, ey: 30, gs: 300 }, par, ['35R'], T).rwy, '35R', 'only the runway in use');
assert.strictEqual(predictLanding({ ex: 15, ey: 30, gs: 300 }, par, [], T), null, 'no runways in use known: no guess');
assert.strictEqual(predictLanding({ ex: 15, ey: 30, gs: 30 }, par, ['17L'], T), null, 'not flying');
// a shorter crosswind runway (13/31, north-west of the field) is for light aircraft only
const xw = { ...par, rw: [...par.rw, ['13', '31', 35 + 2 * nm, -97 - 2 * nm / Math.cos(35 * Math.PI / 180), 35 + nm, -97 - nm / Math.cos(35 * Math.PI / 180), 6000, 100]] };
assert.strictEqual(predictLanding({ ex: -40, ey: 40, gs: 400 }, xw, ['17L', '17R', '13'], T).rwy, '17R', 'a jet from the north-west: the west parallel');
assert.strictEqual(predictLanding({ ex: -40, ey: 40, gs: 120, cat: 'A1' }, xw, ['17L', '17R', '13'], T).rwy, '13', 'a light aircraft: the crosswind runway');

console.log('board tests passed');
