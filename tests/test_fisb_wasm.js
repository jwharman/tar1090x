#!/usr/bin/env node
// FIS-B in plotter.wasm: builds UAT uplinks (METAR, TAF and PIREP text, an
// AIRMET polygon, a NEXRAD block), feeds them to html/fisb.js and to the C
// decoder in plotter.wasm, and checks both see the same products. Then checks
// the map layer draws them, Options toggles them and a click shows details.
'use strict';
const assert = require('assert');
const fs = require('fs');
const path = require('path');

const html = path.join(__dirname, '..', 'html');
const Fisb = require(path.join(html, 'fisb.js'));
const NOW = Date.UTC(2026, 11, 17, 19, 0);

// ---- encoders ----
const DLAC = '\x03ABCDEFGHIJKLMNOPQRSTUVWXYZ\x1A\t\x1E\n| !"#$%&\'()*+,-./0123456789:;<=>?';
function dlac(text) {
    const codes = [...text].map((c) => { const k = DLAC.indexOf(c); assert.ok(k >= 0 && k !== 28, 'DLAC ' + c); return k; });
    while (codes.length % 4) codes.push(0x1E === 0 ? 0 : 29);
    const out = [];
    for (let i = 0; i < codes.length; i += 4) {
        const [a, b, c, d] = codes.slice(i, i + 4);
        out.push((a << 2) | (b >> 4), ((b & 15) << 4) | (c >> 2), ((c & 3) << 6) | d);
    }
    return out;
}
class Bits {
    constructor() { this.bits = []; }
    put(v, n) { for (let i = n - 1; i >= 0; i--) this.bits.push(Math.floor(v / 2 ** i) % 2); return this; }
    bytes() { const b = []; for (let i = 0; i < this.bits.length; i += 8) { let v = 0; for (let k = 0; k < 8; k++) v = v * 2 + (this.bits[i + k] || 0); b.push(v); } return b; }
}
const apdu = (pid, hour, minute, payload) => new Bits().put(0, 3).put(pid, 11).put(0, 1).put(0, 2).put(hour, 5).put(minute, 6).bytes().concat(payload);
const angle = (deg, bits) => Math.round(((deg + 360) % 360) / 360 * 2 ** bits) % 2 ** bits;
function uplink(frames, lat = 34.9, lon = -98.6) {
    const p = new Uint8Array(432);
    const la = angle(lat, 24), lo = angle(lon, 24);
    p[0] = la >> 15; p[1] = (la >> 7) & 255; p[2] = ((la & 127) << 1) | (lo >> 23);
    p[3] = (lo >> 15) & 255; p[4] = (lo >> 7) & 255; p[5] = ((lo & 127) << 1) | 1;
    p[6] = 0xA0; p[7] = 0x30;
    let i = 8;
    for (const f of frames) {
        p[i] = f.length >> 1; p[i + 1] = ((f.length & 1) << 7) | 0;
        p.set(f, i + 2);
        i += 2 + f.length;
    }
    const enc = new Uint8Array(552);
    for (let block = 0; block < 6; block++) for (let k = 0; k < 72; k++) enc[k * 6 + block] = p[block * 72 + k];
    return Buffer.from(enc).toString('hex');
}
const texts = [
    'METAR KOKC 171852Z 18012KT 10SM FEW250 12/M03 A3001 RMK AO2',
    'METAR KTUL 171853Z 16008KT 2SM BR OVC008 09/08 A2998',
    'TAF KOKC 171720Z 1718/1824 18012KT P6SM FEW250\n FM180200 17008KT P6SM SCT250',
    'PIREP OKC 171840Z OKC UA /OV OKC090020/TM 1840/FL080/TP C172/TB MOD/RM TEST',
    'PIREP TUL 171845Z TUL UUA /OV KTUL180030/TM 1845/FL120/TP B738/IC SEV RIME',
];
const textApdu = apdu(413, 18, 55, dlac(texts.join('\x1E') + '\x1E'));
// AIRMET 11, graphic record: polygon with altitudes (option 3), active now
function airmet() {
    const verts = [[36, -99], [36, -96], [34.5, -96], [34.5, -99]];
    const rec = [0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0];
    const number = 77, year = 26;
    rec[1] = (number >> 8) & 0x3F; rec[2] = number & 255; rec[3] = year << 1; rec[4] = 0;   /* record 1, no label */
    rec[7] = 0; rec[8] = 0;
    rec[9] = (0 << 6) | (0 << 4) | 3;   /* no times, polygon with altitudes */
    rec[10] = verts.length - 1;
    const v = new Bits();
    for (const [la, lo] of verts) v.put(angle(lo, 19), 19).put(angle(la, 19), 19).put(80, 10);
    const all = rec.concat(v.bytes());
    all[0] = all.length >> 2; all[1] |= (all.length & 3) << 6;
    const loc = dlac('KZFW').slice(0, 3);
    return apdu(11, 18, 40, [8 << 4, 1 << 4, ...loc, 0].concat(all));
}
// NEXRAD CONUS (64), scale 1, block over Oklahoma City: heavy rain (6) in the first row
function radar(minute = 50, lon = -98) {
    const row = Math.floor(35.6 * 15), col = Math.floor((360 + lon) / 0.8), block = row * 450 + col;
    const d = [0x80 | (1 << 4) | (block >> 16), (block >> 8) & 255, block & 255];
    d.push(((32 - 1) << 3) | 6, ((32 - 1) << 3) | 0, ((32 - 1) << 3) | 0, ((32 - 1) << 3) | 0);
    return apdu(64, 18, minute, d);
}
const uplinks = [uplink([textApdu]), uplink([airmet()]), uplink([radar()])];
// stations: KOKC and KTUL, navaid OKC (variation 3 east is digit (3+21)/1.5 = 16 -> 'g')
const b36 = (v, n) => v.toString(36).padStart(n, '0');
const pos = (lat, lon) => b36(Math.round((lat + 90) * 100), 3) + b36(Math.round((lon + 180) * 100), 3);
const STATIONS = 'KOKC' + pos(35.39, -97.6) + 'KTUL' + pos(36.2, -95.89) + '|OKC' + pos(35.36, -97.61) + 'g';

async function main() {
    // reference: fisb.js
    Fisb.setStations(STATIONS);
    const ref = new Fisb.Decoder({ now: () => NOW });
    for (const h of uplinks) ref.ingestUplink(Fisb.deinterleave(h), { timestampMs: NOW });
    const refText = [...ref.texts.values()];
    assert.strictEqual(refText.length, 5, 'fisb.js decodes the test uplinks');

    const W = 1000, H = 700;
    let X;
    const stored = [];
    const str = (p) => { const m = new Uint8Array(X.memory.buffer); let e = p; while (m[e]) e++; return Buffer.from(m.subarray(p, e)).toString('latin1'); };
    const requests = [];
    const posts = [];
    const pages = [];
    const env = { fetch(id, p, n) { requests.push([id, Buffer.from(new Uint8Array(X.memory.buffer, p, n)).toString()]); }, post(id, p, n) { posts.push(id); }, store(p, n) { stored.push(Buffer.from(new Uint8Array(X.memory.buffer, p, n)).toString()); }, log() {}, cursor() {}, page(k, p, n) { pages.push([k, Buffer.from(new Uint8Array(X.memory.buffer, p, n)).toString()]); }, open() {} };
    ({ instance: { exports: X } } = await WebAssembly.instantiate(fs.readFileSync(path.join(html, 'plotter.wasm')), { env }));
    const cfg = Buffer.from(`fisb=1\nroutes=http://routes.test/routeset\nroutes_on=1\nfisb_stations=fisb_stations.js\naero=aero.bin\nepoch=${NOW - 1000}\nlat=35.4\nlon=-97.4\nzoom=8\nsettings=ls=0&v=2&dk=0&fw=481\n`);
    new Uint8Array(X.memory.buffer, X.config_buf(), cfg.length).set(cfg);
    X.init(cfg.length); X.resize(W, H, 1);
    let t = 1000;
    X.frame(t);
    const feed = (h) => { new Uint8Array(X.memory.buffer, X.fisb_buf(), 1104).set(Buffer.from(h, 'latin1')); X.fisb(1104, NOW); };
    for (const h of uplinks) feed(h);
    X.frame(t += 16);
    const st = requests.find(([, u]) => u === 'fisb_stations.js');
    assert.ok(st, 'asks for the station table once uplinks arrive');
    const body = Buffer.from(`(function(){const data = '${STATIONS}';})();`);
    const q = X.alloc(body.length); new Uint8Array(X.memory.buffer, q, body.length).set(body); X.fetched(st[0], q, body.length, 200);
    X.frame(t += 3000);
    const ae = requests.find(([, u]) => u === 'aero.bin');   // the airports: a METAR station that is one links to its page
    assert.ok(ae, 'asks for aero.bin');
    const ab = fs.readFileSync(path.join(html, 'aero.bin')), aq = X.alloc(ab.length);
    new Uint8Array(X.memory.buffer, aq, ab.length).set(ab); X.fetched(ae[0], aq, ab.length, 200);
    X.frame(t += 16);

    // the same products as fisb.js
    const dump = str(X.fisb_debug()).trim().split('\n');
    const metars = dump.filter((l) => l[0] === 'M').sort();
    assert.deepStrictEqual(metars, refText.filter((x) => x.kind === 'METAR').map((x) => `M ${x.id} ${x.category}`).sort());
    assert.deepStrictEqual(dump.filter((l) => l[0] === 'T'), ['T KOKC']);
    const pireps = dump.filter((l) => l[0] === 'P').sort();
    const refP = refText.filter((x) => x.kind === 'PIREP').map((x) => {
        const p = Fisb.parsePirep(x.text), at = Fisb.pirepPosition(p, ref);
        return `P ${p.severity} ${at[0].toFixed(2)} ${at[1].toFixed(2)}`;
    }).sort();
    assert.deepStrictEqual(pireps, refP, 'PIREP severity and position');
    const reports = dump.filter((l) => l[0] === 'R');
    assert.deepStrictEqual(reports, [...ref.reports.values()].map((r) => `R ${r.productId}/${r.year}/${r.number}/${r.location} ${r.shapes.length} ${r.text.length}`));
    assert.ok(dump.includes(`G 64 ${ref.grids.get(64).size}`), 'radar block stored');

    // drawn: VFR (34, 170, 34) and IFR (238, 34, 34) dots, AIRMET orange, heavy rain red
    const fb = () => new Uint32Array(X.memory.buffer, X.fb(), W * H);
    const count = (r, g, b, tol = 30) => { let n = 0; for (const v of fb()) if (Math.abs((v & 255) - r) + Math.abs(((v >> 8) & 255) - g) + Math.abs(((v >> 16) & 255) - b) < tol) n++; return n; };
    const vfr = count(34, 170, 34, 12), ifr = count(238, 34, 34, 12), radarPx = fb().filter((v) => (v & 255) > 180 && ((v >> 8) & 255) < 110 && ((v >> 16) & 255) < 110).length;   /* 65% red over the map */
    assert.ok(vfr > 30, 'VFR METAR dot: ' + vfr);
    assert.ok(ifr > 30, 'IFR METAR dot: ' + ifr);
    assert.ok(radarPx > 500, 'radar drawn: ' + radarPx);

    // Options: METAR / TAF stations off hides the dots, and is saved
    X.key(79); X.frame(t += 16);
    const opt = (c, r) => { const g = new Float32Array(X.memory.buffer, X.layout_debug(), 8); return [g[0] + c * g[2] + 60, g[1] + 8 + r * g[3] + g[3] / 2]; };
    const click = ([x, y]) => { X.pointer(0, 1, x, y); X.pointer(2, 1, x, y); };
    click(opt(1, 25));
    X.key(27); X.frame(t += 16); X.frame(t += 2500);
    assert.ok(/fw=\d+/.test(stored.at(-1)) && !(+stored.at(-1).match(/fw=(\d+)/)[1] & 32), 'METAR layer off saved: ' + stored.at(-1));
    assert.ok(count(34, 170, 34, 12) < vfr / 4, 'METAR dots hidden');
    X.key(79); X.frame(t += 16);
    click(opt(1, 25));
    X.key(27); X.frame(t += 16); X.frame(t += 2500);

    // dark map: water and land go dark, the weather colours stay
    X.key(79); X.frame(t += 16);
    click(opt(1, 1));
    X.key(27); X.frame(t += 16);
    assert.ok(/dk=1/.test(stored.at(-1)), 'dark map saved');
    let dark = 0; for (const v of fb()) if (((v & 255) + ((v >> 8) & 255) + ((v >> 16) & 255)) < 330) dark++;
    assert.ok(dark > W * H * 0.5, 'map is dark: ' + dark);
    assert.ok(count(34, 170, 34, 12) > 30, 'METAR colour kept in dark mode');

    // clicking the KOKC dot selects it (details panel), Esc closes
    const lx = (lon) => (lon + 97.4) / 360 * 256 * 2 ** 8 + W / 2;
    const my = (lat) => { const s = Math.sin(lat * Math.PI / 180); return 0.5 - Math.log((1 + s) / (1 - s)) / (4 * Math.PI); };
    const ly = (lat) => (my(lat) - my(35.4)) * 256 * 2 ** 8 + H / 2;
    const before = fb().slice();
    X.pointer(0, 1, lx(-97.6), ly(35.39)); X.pointer(2, 1, lx(-97.6), ly(35.39)); X.frame(t += 400);
    let changed = 0; const now = fb(); for (let y = 140; y < 400; y++) for (let x = 10; x < 400; x++) if (now[y * W + x] !== before[y * W + x]) changed++;
    assert.ok(changed > 3000, 'details panel opened: ' + changed);
    // its "Airport page" button opens KOKC's board page in a new tab
    // amber (a little lighter than RGB(200, 140, 20) as drawn); it starts at the panel's padding, x 20; measured along its top, above the text
    const amber = (v) => { const r = v & 255, g = (v >> 8) & 255, b = (v >> 16) & 255; return r > 185 && g > 120 && g < 190 && b < 80 && r - g > 40; };
    let bx0 = 22, by0 = H, bx1 = -1, by1 = -1;
    { const f = fb(); for (let y = 0; y < H; y++) if (amber(f[y * W + 24])) { by0 = Math.min(by0, y); by1 = Math.max(by1, y); }
      if (by1 >= 0) { const y = by0 + 1; bx1 = 24; while (bx1 < W && amber(f[y * W + bx1 + 1])) bx1++; } }
    assert.ok(bx1 - bx0 > 60 && by1 - by0 > 10 && by1 - by0 < 30, `airport page button drawn: ${bx0},${by0} - ${bx1},${by1}`);
    X.pointer(0, 1, (bx0 + bx1) / 2, (by0 + by1) / 2); X.pointer(2, 1, (bx0 + bx1) / 2, (by0 + by1) / 2); X.frame(t += 16);
    assert.deepStrictEqual(pages.filter((x) => x[0] === 4), [[4, 'board.html?airport=KOKC']], 'opens the board page in a new tab: ' + JSON.stringify(pages));
    X.key(27); X.frame(t += 16);

    // hovering a station or a PIREP shows its tooltip (no click needed); leaving hides it
    const quiet = fb().slice();
    const near = (x0, y0) => { x0 = Math.round(x0); y0 = Math.round(y0); const f = fb(); let n = 0; for (let y = Math.max(0, y0 - 300); y < Math.min(H, y0 + 300); y++) for (let x = Math.max(0, x0 - 420); x < Math.min(W, x0 + 420); x++) if (f[y * W + x] !== quiet[y * W + x]) n++; return n; };
    X.pointer(1, 1, lx(-97.6), ly(35.39)); X.frame(t);
    const metarTip = near(lx(-97.6), ly(35.39));
    assert.ok(metarTip > 3000, 'METAR/TAF tooltip drawn: ' + metarTip);
    const okc = refText.find((x) => x.kind === 'PIREP' && x.text.includes('OKC090020'));
    const at = Fisb.pirepPosition(Fisb.parsePirep(okc.text), ref);
    X.pointer(1, 1, lx(at[1]), ly(at[0])); X.frame(t);
    const pirepTip = near(lx(at[1]), ly(at[0]));
    assert.ok(pirepTip > 3000, 'PIREP tooltip drawn: ' + pirepTip);
    X.pointer(4, 1, 0, 0); X.frame(t);
    assert.ok(near(lx(-97.6), ly(35.39)) < 50, 'tooltip hidden after leaving');

    // the loop: an older radar frame further west; P plays from the oldest frame
    const reddish = (x0, x1) => { const f = fb(); let n = 0; for (let y = 0; y < H; y++) for (let x = Math.max(0, x0); x < Math.min(W, x1); x++) { const v = f[y * W + x]; const r = v & 255; if (r > 120 && r > 2.5 * ((v >> 8) & 255) && r > 2.5 * ((v >> 16) & 255)) n++; } return n; };
    /* scale-1 blocks are 4 degrees wide: the older one reaches west of the newer, the newer east of the older */
    const westX = Math.round(lx(-99.6) - 60), eastX = Math.round(lx(-98) + 380);
    feed(uplink([radar(35, -99.6)]));
    for (let i = 0; i < 3; i++) X.frame(t += 2100);
    assert.match(str(X.fisb_debug()), /^F 2 /m, 'two radar frames kept');
    const liveEast = reddish(eastX, eastX + 20);
    assert.ok(liveEast > 50, 'newest frame drawn live: ' + liveEast);
    X.key(80); X.frame(t += 16); X.frame(t += 16);
    assert.ok(reddish(westX, westX + 20) > 50 && reddish(eastX, eastX + 20) < liveEast / 2, 'older frame shown while playing');
    X.frame(t += 700); X.frame(t += 16);
    assert.ok(reddish(eastX, eastX + 20) > 50, 'loop moved on to the newest frame');
    X.key(80); X.frame(t += 16);

    // weather tied to an aircraft: WX1 is 20 nm east of OKC at 8,500 ft, inside the AIRMET, flying OKC to TUL
    {
        const cstr = (p) => { const m = new Uint8Array(X.memory.buffer); let e = p; while (m[e]) e++; return Buffer.from(m.subarray(p, e)).toString('latin1'); };
        const give = (id, body) => { const b = Buffer.from(body); const q = X.alloc(b.length); new Uint8Array(X.memory.buffer, q, b.length).set(b); X.fetched(id, q, b.length, 200); };
        const ac = { now: NOW / 1000, messages: 1, aircraft: [{ hex: 'c0ffee', flight: 'WX1     ', alt_baro: 8500, gs: 120, track: 90, lat: 35.37, lon: -97.2, seen_pos: 0.2, seen: 0.1, type: 'adsb_icao', mlat: [], tisb: [] }] };
        const acReq = requests.filter(([, u]) => u === 'data/aircraft.json').at(-1);
        give(acReq[0], JSON.stringify(ac));
        X.frame(t += 16);
        assert.ok(posts.length >= 1, 'route asked for');
        give(posts.at(-1), JSON.stringify([{ callsign: 'WX1', _airports: [{ icao: 'KOKC' }, { icao: 'KTUL' }] }]));
        X.key(78, 0); X.frame(t += 16);   /* N: the nearest aircraft */
        const info = cstr(X.info_text());
        assert.ok(/Destination KTUL IFR: METAR KTUL/.test(info), 'destination METAR in the info panel:\n' + info);
        assert.ok(/Inside AIRMET/.test(info), 'inside the AIRMET:\n' + info);
        assert.ok(/PIREP \d+ nm C172 FL080\s+TB MOD/.test(info), 'PIREP near it at its altitude:\n' + info);
        assert.ok(!/B738/.test(info), 'the PIREP at 12,000 ft near Tulsa is not near it');
        X.key(27, 0); X.frame(t += 16);
    }

    // memory stays flat with uplinks repeating
    const mem0 = X.memory.buffer.byteLength;
    for (let i = 0; i < 3000; i++) feed(uplinks[i % 3]);
    for (let i = 0; i < 50; i++) X.frame(t += 300);
    assert.ok(X.memory.buffer.byteLength <= mem0 + 1048576, 'memory flat');
    console.log(`FIS-B wasm tests passed (${metars.length} METAR, ${pireps.length} PIREP, ${reports.length} report)`);
}
main().catch((e) => { console.error(e); process.exit(1); });
