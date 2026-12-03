'use strict';

const assert = require('assert');
const path = require('path');
const Fisb = require(path.join(__dirname, '..', 'html', 'fisb.js'));

const encoded = new Uint8Array(552);
for (let i = 0; i < encoded.length; i++) encoded[i] = i & 0xff;
const payload = Fisb.deinterleave(encoded);
assert.strictEqual(payload.length, 432);
assert.strictEqual(payload[0], encoded[0]);
assert.strictEqual(payload[1], encoded[6]);
assert.strictEqual(payload[72], encoded[1]);
assert.strictEqual(Fisb.deinterleave(new Uint8Array(551)), null);

const decoder = new Fisb.Decoder({ now: () => 1700000000000 });
assert.strictEqual(decoder.ingestUplink(new Uint8Array(431)), null);
assert.ok(decoder.ingestUplink(new Uint8Array(432)));
assert.strictEqual(decoder.stats.uplinks, 1);
const stationPayload = new Uint8Array(432);
stationPayload[0] = 1;
decoder.ingestUplink(stationPayload);
const station = [...decoder.stations.values()][0];
assert.strictEqual(station.frames, 0);
assert.strictEqual(station.errors, 0);
assert.deepStrictEqual(station.products, {});
assert.deepStrictEqual(station.productRxMs, {});
assert.strictEqual(decoder.stats.segmentFilesCompleted, 0);
assert.strictEqual(decoder.stats.segmentFilesExpired, 0);
assert.deepStrictEqual(decoder.stats.dispositions, { new: 0, updated: 0, repeated: 0 });
decoder.storeGrid(63, { blockNumber: 10, scale: 0, south: false, bins: new Uint8Array(128) }, 1700000000000, 1700000000000);
decoder.storeGrid(63, { blockNumber: 10, scale: 0, south: false, bins: new Uint8Array(128) }, 1700000060000, 1700000060000);
assert.strictEqual(decoder.gridHistory.get(63).size, 2);
assert.deepStrictEqual([...new Set([...decoder.gridHistory.get(63).values()].map((item) => item.timeMs))], [1700000000000, 1700000060000]);

const outlines = Fisb.reportOutlines({ shapes: [{
    shape: 'polygon', points: [[35, -98], [36, -98], [36, -97]], element: 'ICING',
    conditions: ['PCPN'], agl: true, lo: 2000, hi: 8000, startMs: 1700000000000, stopMs: 1700003600000,
}] });
assert.strictEqual(outlines.length, 1);
assert.strictEqual(outlines[0].element, 'ICING');
assert.strictEqual(outlines[0].agl, true);
assert.deepStrictEqual(outlines[0].conditions, ['PCPN']);
assert.deepStrictEqual(outlines[0].times, [[1700000000000, 1700003600000]]);

assert.strictEqual(Fisb.reportCategory({
    productId: 8,
    product: 'NOTAM',
    text: 'SPECIAL SECURITY INSTRUCTIONS CONCERNING NATIONAL SECURITY AND UNITED STATES TERRITORIAL AIRSPACE',
}), 'national-security');
assert.strictEqual(Fisb.reportCategory({ productId: 18, product: 'TFR', text: 'LOCAL RESTRICTION' }), 'tfr');
assert.strictEqual(Fisb.reportCategory({ productId: 18, product: 'TFR', text: 'SECURITY...SPECIAL SECURITY INSTRUCTIONS FOR UNMANNED AIRCRAFT SYSTEM OPERATIONS NATIONWIDE' }), 'national-security');
assert.strictEqual(Fisb.reportCategory({ productId: 11, product: 'AIRMET', text: '' }), 'airmet');
assert.strictEqual(Fisb.reportCategory({ productId: 14, product: 'G-AIRMET', text: '' }), 'airmet');
assert.strictEqual(Fisb.reportCategory({ productId: 12, product: 'SIGMET', text: '' }), 'sigmet');
assert.strictEqual(Fisb.reportCategory({ productId: 8, product: 'NOTAM', text: 'RWY CLOSED' }), 'notam');
assert.deepStrictEqual(Fisb.notamClosureTypes('NOTAM-D KSWO.12/024 SWO TWY A BTN TWY A4 AND APCH END RWY 35 CLSD'), ['Taxiway']);
assert.deepStrictEqual(Fisb.notamClosureTypes('NOTAM-D KSWO.12/020 SWO TWY B BTN RWY 17/35 AND TWY A CLSD'), ['Taxiway']);
assert.deepStrictEqual(Fisb.notamClosureTypes('NOTAM-D KSWO.12/030 SWO RWY 17/35 BTN TWY A AND TWY B CLSD'), ['Runway']);
assert.deepStrictEqual(Fisb.notamClosureTypes('RWY 17 CLSD. TWY A CLSD'), ['Runway', 'Taxiway']);

const pirep = Fisb.parsePirep('PIREP BFV 301947Z OKC UA /OV BFV290045/TM 1947/FL340/TP B38M/TA M05/WV 27025G35KT/TB MOD OCNL CHOP/IC LGT RIME/RM TEST REPORT');
assert.strictEqual(pirep.station, 'OKC');
assert.strictEqual(pirep.urgent, false);
assert.strictEqual(pirep.altitudeFt, 34000);
assert.strictEqual(pirep.issued, '30 19:47Z');
const pirepDetails = Object.fromEntries(Fisb.pirepDetails(pirep));
assert.strictEqual(pirepDetails.Altitude, '34,000 ft MSL (FL340)');
assert.strictEqual(pirepDetails.Temperature, '-5 °C / 23 °F (M05)');
assert.strictEqual(pirepDetails.Wind, '270° at 25 kt, gusting 35 kt (27025G35KT)');
assert.match(pirepDetails.Turbulence, /moderate occasional chop/);
assert.match(pirepDetails.Icing, /light rime ice/);
const urgentPirep = Fisb.parsePirep('PIREP OKC 302015Z OKC UUA /OV OKC/TM 2015/FL080/TB SEV');
assert.strictEqual(urgentPirep.urgent, true);
assert.strictEqual(Object.fromEntries(Fisb.pirepDetails(urgentPirep)).Report, 'Urgent pilot report (UUA)');

Fisb.setStations('KAAA6Y0DW0KBBB70SDYS|');
assert.strictEqual(Fisb.nearestStation([0.1, 0.1]).id, 'KAAA');
assert.strictEqual(Fisb.nearestStation([1.1, 1.1]).id, 'KBBB');

console.log('fisb decoder smoke tests passed');
