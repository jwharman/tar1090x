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

console.log('fisb decoder smoke tests passed');
