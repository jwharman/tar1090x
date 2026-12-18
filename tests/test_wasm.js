'use strict';
// tar1090.wasm must give exactly the results of the JavaScript code it replaces.
const assert = require('assert');
const fs = require('fs');
const path = require('path');
const vm = require('vm');

const html = path.join(__dirname, '..', 'html');
const TarWasm = require(path.join(html, 'wasm.js'));
TarWasm.load(fs.readFileSync(path.join(html, 'tar1090.wasm')));
assert.ok(TarWasm.ready);

// Deterministic PRNG so failures reproduce.
let seed = 12345;
const rand = () => ((seed = (Math.imul(seed, 1103515245) + 12345) >>> 0) / 4294967296);
const randInt = (n) => Math.floor(rand() * n);

// ---- binCraft: wqiJs vs wqiFromWasm --------------------------------------------
const ctx = { TarWasm, SiteLat: 0, SiteLon: 0, nogpsOnly: false, onLocationChange() {}, console, navigator: {}, globalThis: null };
vm.createContext(ctx);
vm.runInContext(fs.readFileSync(path.join(html, 'formatter.js'), 'utf8').replace('const WQI_WASM_MIN_AIRCRAFT = 1500;', 'const WQI_WASM_MIN_AIRCRAFT = 0;'), ctx);

function makeBinCraft(version, stride, count, flags) {
    const buf = new ArrayBuffer(stride * (count + 1));
    const u8 = new Uint8Array(buf);
    for (let i = stride; i < u8.length; i++) u8[i] = randInt(256);
    const u32 = new Uint32Array(buf, 0, 13);
    u32[0] = 123456; u32[1] = 400; u32[2] = stride; u32[10] = version; u32[11] = 5000; u32[12] = flags;
    const dv = new DataView(buf);
    for (let n = 1; n <= count; n++) {
        if (rand() < 0.2) dv.setInt32(n * stride + 12, 2147483647, true);  // no position
        if (rand() < 0.3) for (let i = 78; i < 104; i++) if (rand() < 0.2) u8[n * stride + i] = 0;
    }
    return buf;
}

let cases = 0;
for (const [version, stride] of [[20250403, 116], [20240218, 112], [20240218, 116], [20230101, 112], [20230101, 108], [20230101, 116]]) {
    for (const flags of [0, 1]) {
        for (const nogps of [false, true]) {
            const buf = makeBinCraft(version, stride, 300, flags);
            ctx.nogpsOnly = nogps;
            const a = { buffer: buf.slice(0) }, b = { buffer: buf.slice(0) };
            const h = vm.runInContext('wqiHeader', ctx)(a);
            vm.runInContext('wqiJs', ctx)(a, h);
            ctx.wqi(b);
            assert.ok(b.aircraft);
            assert.strictEqual(b.aircraft.length, a.aircraft.length);
            for (let i = 0; i < a.aircraft.length; i++) {
                assert.deepStrictEqual(b.aircraft[i], a.aircraft[i], `v${version} stride ${stride} flags ${flags} nogps ${nogps} aircraft ${i}`);
                assert.deepStrictEqual(Object.keys(b.aircraft[i]), Object.keys(a.aircraft[i]));
            }
            for (const k of ['now', 'messages', 'messageRate', 'south', 'west', 'north', 'east', 'globeIndex']) assert.strictEqual(b[k], a[k]);
            cases++;
        }
    }
}

// Timing on a large message (informational).
{
    ctx.nogpsOnly = false;
    const buf = makeBinCraft(20250403, 116, 8000, 0);
    const time = (fn) => { for (let i = 0; i < 5; i++) fn(); const t = process.hrtime.bigint(); for (let i = 0; i < 40; i++) fn(); return Number(process.hrtime.bigint() - t) / 40e6; };
    const wqiHeader = vm.runInContext('wqiHeader', ctx), wqiJs = vm.runInContext('wqiJs', ctx);
    const js = time(() => { const d = { buffer: buf }; wqiJs(d, wqiHeader(d)); });
    const wa = time(() => { const d = { buffer: buf }; ctx.wqi(d); });
    console.log(`binCraft 8000 aircraft: JavaScript ${js.toFixed(2)} ms, WebAssembly ${wa.toFixed(2)} ms`);
}

// ---- EGM96: tar1090.wasm + egm96.bin vs egm96-universal ------------------------
const egm96 = require(path.join(html, 'libs', 'egm96-universal-1.1.0.min.js'));
const bin = fs.readFileSync(path.join(html, 'egm96.bin'));
TarWasm.loadGeoid(bin.buffer.slice(bin.byteOffset, bin.byteOffset + bin.byteLength)).then((ok) => {
    assert.ok(ok, 'geoid loaded');
    const points = [[90, 0], [-90, 0], [0, 0], [0, 180], [0, -180], [89.99, 359.9], [-89.9, -179.99], [45.25, 7.5], [51.5, -0.12]];
    for (let i = 0; i < 20000; i++) points.push([rand() * 180 - 90, rand() * 720 - 360]);
    for (const [lat, lon] of points) {
        const want = egm96.meanSeaLevel(lat, lon), got = TarWasm.geoidHeight(lat, lon);
        assert.ok(Math.abs(want - got) < 1e-9, `geoid ${lat},${lon}: ${got} != ${want}`);
        assert.strictEqual(TarWasm.egm96.ellipsoidToEgm96(lat, lon, 1000), 1000 - got);
    }

    // ---- FIS-B: deinterleave, hex parsing and grid run-length decoding -----------
    const Fisb = require(path.join(html, 'fisb.js'));
    const withoutWasm = (fn) => { delete globalThis.TarWasm; try { return fn(); } finally { globalThis.TarWasm = TarWasm; } };
    for (let k = 0; k < 200; k++) {
        const enc = new Uint8Array(552).map(() => randInt(256));
        const hex = Buffer.from(enc).toString('hex');
        const hexMixed = k & 1 ? hex.toUpperCase() : hex;
        const ref = withoutWasm(() => Fisb.deinterleave(enc));
        assert.deepStrictEqual(Fisb.deinterleave(enc), ref);
        assert.deepStrictEqual(Fisb.deinterleave(hexMixed), ref);
        assert.deepStrictEqual(withoutWasm(() => Fisb.deinterleave(hexMixed)), ref);
        for (const productId of [63, 64, 70, 71, 84, 90, 91, 103]) {
            const d = new Uint8Array(3 + randInt(60)).map(() => randInt(256));
            d[0] |= 0x80;  // non-empty block
            if (rand() < 0.3) for (let i = 3; i < d.length; i++) if (rand() < 0.3) d[i] = 0xE0 | (d[i] & 15);
            if (rand() < 0.2) d[3 + randInt(d.length - 3 || 1)] = 0xF8;
            assert.deepStrictEqual(Fisb.decode.grid(d, productId), withoutWasm(() => Fisb.decode.grid(d, productId)), `grid ${productId}`);
        }
    }
    assert.deepStrictEqual(Fisb.hexToBytes('0aG1 f-1ZZ'), new Uint8Array([10, 0, 15, 255, 0]));
    console.log(`tar1090.wasm tests passed (${cases} binCraft cases)`);
}).catch((e) => { console.error(e); process.exit(1); });
