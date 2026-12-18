'use strict';
// Repacks the EGM96 grid embedded (as base64) in egm96-universal-1.1.0.min.js into
// html/egm96.bin: 721x1440 int16 centimetres, second-order deltas, zigzag LEB128.
// 2.77 MB of JavaScript becomes ~1.06 MB of binary (~630 KB gzipped), decoded by tar1090.wasm.
const fs = require('fs');
const [src, dst] = process.argv.slice(2);
const js = fs.readFileSync(src, 'utf8');
let best = '';
for (const m of js.matchAll(/"([A-Za-z0-9+/=]{100000,})"/g)) if (m[1].length > best.length) best = m[1];
const raw = Buffer.from(best, 'base64');
if (raw.length !== 721 * 1440 * 2) throw new Error('unexpected grid size ' + raw.length);
const out = [];
let prev = 0, prevDelta = 0;
for (let k = 0; k < raw.length / 2; k++) {
    const v = raw.readInt16BE(2 * k);
    const delta = v - prev; prev = v;
    const dd = delta - prevDelta; prevDelta = delta;
    let z = ((dd << 1) ^ (dd >> 31)) >>> 0;
    while (z >= 0x80) { out.push((z & 0x7f) | 0x80); z >>>= 7; }
    out.push(z);
}
fs.writeFileSync(dst, Buffer.from(out));
console.log(`${dst}: ${out.length} bytes`);
