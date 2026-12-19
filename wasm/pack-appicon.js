#!/usr/bin/env node
// Draws the app icons for the installable page (html/images/wasm1090-192.png
// and -512.png): an aircraft over range rings on the dark map colour.
//   node wasm/pack-appicon.js
'use strict';
const fs = require('fs'), path = require('path'), zlib = require('zlib');

function png(w, h, rgba) {
    const raw = Buffer.alloc((w * 4 + 1) * h);
    for (let y = 0; y < h; y++) { raw[y * (w * 4 + 1)] = 0; rgba.copy(raw, y * (w * 4 + 1) + 1, y * w * 4, (y + 1) * w * 4); }
    const table = []; for (let n = 0; n < 256; n++) { let c = n; for (let k = 0; k < 8; k++) c = c & 1 ? 0xedb88320 ^ (c >>> 1) : c >>> 1; table[n] = c >>> 0; }
    const crc = (b) => { let x = 0xffffffff; for (const v of b) x = table[(x ^ v) & 255] ^ (x >>> 8); return (x ^ 0xffffffff) >>> 0; };
    const chunk = (k, d) => { const l = Buffer.alloc(4); l.writeUInt32BE(d.length); const kd = Buffer.concat([Buffer.from(k), d]); const c = Buffer.alloc(4); c.writeUInt32BE(crc(kd)); return Buffer.concat([l, kd, c]); };
    const ih = Buffer.alloc(13); ih.writeUInt32BE(w, 0); ih.writeUInt32BE(h, 4); ih[8] = 8; ih[9] = 6;
    return Buffer.concat([Buffer.from([137, 80, 78, 71, 13, 10, 26, 10]), chunk('IHDR', ih), chunk('IDAT', zlib.deflateSync(raw, { level: 9 })), chunk('IEND', Buffer.alloc(0))]);
}

// an airliner seen from above, nose up, in a 0..1 box
const plane = [[0.5, 0.06], [0.54, 0.12], [0.545, 0.38], [0.92, 0.58], [0.92, 0.64], [0.545, 0.53], [0.54, 0.78], [0.66, 0.87], [0.66, 0.91],
    [0.5, 0.875], [0.34, 0.91], [0.34, 0.87], [0.46, 0.78], [0.455, 0.53], [0.08, 0.64], [0.08, 0.58], [0.455, 0.38], [0.46, 0.12]];
const inPoly = (x, y, p) => { let c = false; for (let i = 0, j = p.length - 1; i < p.length; j = i++) if ((p[i][1] > y) !== (p[j][1] > y) && x < (p[j][0] - p[i][0]) * (y - p[i][1]) / (p[j][1] - p[i][1]) + p[i][0]) c = !c; return c; };

function icon(n) {
    const S = 4, buf = Buffer.alloc(n * n * 4);
    const bg = [27, 29, 36], ring = [70, 100, 150], fill = [150, 90, 235];
    for (let y = 0; y < n; y++) for (let x = 0; x < n; x++) {
        let r = 0, g = 0, b = 0;
        for (let sy = 0; sy < S; sy++) for (let sx = 0; sx < S; sx++) {
            const u = (x + (sx + 0.5) / S) / n, v = (y + (sy + 0.5) / S) / n, d = Math.hypot(u - 0.5, v - 0.5);
            let c = bg;
            if ([0.2, 0.34, 0.48].some((rr) => Math.abs(d - rr) < 0.012)) c = ring;
            const pu = (u - 0.5) / 0.78 + 0.5, pv = (v - 0.5) / 0.78 + 0.5;   // the plane at 78 % so a maskable crop keeps it
            if (inPoly(pu, pv, plane)) c = fill;
            r += c[0]; g += c[1]; b += c[2];
        }
        const o = (y * n + x) * 4;
        buf[o] = r / (S * S); buf[o + 1] = g / (S * S); buf[o + 2] = b / (S * S); buf[o + 3] = 255;
    }
    return png(n, n, buf);
}
for (const n of [192, 512]) {
    const f = path.join(__dirname, '..', 'html', 'images', `wasm1090-${n}.png`);
    fs.writeFileSync(f, icon(n));
    console.log(f, fs.statSync(f).size, 'bytes');
}
