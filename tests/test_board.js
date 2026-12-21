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

console.log('board tests passed');
