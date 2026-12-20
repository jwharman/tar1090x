#!/usr/bin/env node
// Renders html/plotter.wasm headlessly to a PNG, standing in for the page loader.
//
//   node tests/render_plotter.js <out.png> [base-url] [width height dpr] [actions...]
//
// base-url serves data/ and the aircraft database (default: html/ on disk, which
// has no live data). basemap.bin always comes from html/. Actions run in order
// after the first data load: zoom:<dz>, pan:<dx>,<dy>, click:<x>,<y>, bench[:<frames>], select-nearest,
// key:<code> or key:<code>,<char code>, wait:<ms>.
'use strict';
const fs = require('fs');
const path = require('path');
const zlib = require('zlib');

const [out, base = '', W = '1280', H = '800', DPR = '1', ...actions] = process.argv.slice(2);
if (!out) { console.error('usage: node tests/render_plotter.js <out.png> [base-url] [w h dpr] [actions]'); process.exit(1); }
const html = path.join(__dirname, '..', 'html');
const w = +W, h = +H, dpr = +DPR;

function png(file, rgba, w, h) {
    const crcTable = new Int32Array(256).map((_, n) => { let c = n; for (let k = 0; k < 8; k++) c = c & 1 ? 0xedb88320 ^ (c >>> 1) : c >>> 1; return c; });
    const crc = (b) => { let c = -1; for (const x of b) c = crcTable[(c ^ x) & 255] ^ (c >>> 8); return (c ^ -1) >>> 0; };
    const chunk = (type, data) => {
        const t = Buffer.from(type), len = Buffer.alloc(4), c = Buffer.alloc(4);
        len.writeUInt32BE(data.length); c.writeUInt32BE(crc(Buffer.concat([t, data])));
        return Buffer.concat([len, t, data, c]);
    };
    const raw = Buffer.alloc((w * 4 + 1) * h);
    for (let y = 0; y < h; y++) { raw[y * (w * 4 + 1)] = 0; Buffer.from(rgba.buffer, rgba.byteOffset + y * w * 4, w * 4).copy(raw, y * (w * 4 + 1) + 1); }
    const ihdr = Buffer.alloc(13);
    ihdr.writeUInt32BE(w, 0); ihdr.writeUInt32BE(h, 4); ihdr[8] = 8; ihdr[9] = 6;
    fs.writeFileSync(file, Buffer.concat([Buffer.from([137, 80, 78, 71, 13, 10, 26, 10]), chunk('IHDR', ihdr), chunk('IDAT', zlib.deflateSync(raw)), chunk('IEND', Buffer.alloc(0))]));
}

async function main() {
    let X;
    const pending = new Set();
    const str = (p, n) => Buffer.from(new Uint8Array(X.memory.buffer, p, n)).toString('latin1');
    const deliver = (id, bytes, status) => {
        if (!bytes) { X.fetched(id, 0, 0, status); return; }
        const p = X.alloc(bytes.length);
        new Uint8Array(X.memory.buffer, p, bytes.length).set(bytes);
        X.fetched(id, p, bytes.length, status);
    };
    const stats = { requests: [] };
    const env = {
        fetch(id, p, n) {
            const url = str(p, n);
            stats.requests.push(url);
            const job = (async () => {
                if ((url.endsWith('.bin') && !url.includes('/')) || url === 'fisb_stations.js' || !base) {
                    const f = path.join(html, url.split('?')[0]);
                    return fs.existsSync(f) ? [fs.readFileSync(f), 200] : [null, 404];
                }
                const r = await fetch(base.replace(/\/?$/, '/') + url);
                return r.ok ? [Buffer.from(await r.arrayBuffer()), r.status] : [null, r.status];
            })().then(([b, s]) => deliver(id, b, s), () => deliver(id, null, 0)).finally(() => pending.delete(job));
            pending.add(job);
        },
        log(p, n) { console.log('[wasm]', str(p, n)); },
        cursor() {},
        open(p, n) { console.log('[open]', str(p, n)); },
        page(k, p, n) { console.log('[page]', k, str(p, n)); },
        post(id) { setTimeout(() => deliver(id, null, 0)); },   /* no route lookups from here */
        store(p, n) { console.log('[store]', str(p, n)); },
    };
    const { instance } = await WebAssembly.instantiate(fs.readFileSync(path.join(html, 'plotter.wasm')), { env });
    X = instance.exports;
    let db = 'db2';
    if (base) {
        const page = await (await fetch(base)).text();
        const m = /databaseFolder = "([^"]+)"/.exec(page);
        if (m) db = m[1];
    }
    // PLOTTER_VIEW="lat,lon,zoom" starts the map there (like ?lat=&lon=&zoom= on the page)
    const [vlat, vlon, vz] = (process.env.PLOTTER_VIEW || '').split(',');
    const view = vlat ? `lat=${vlat}\nlon=${vlon}\nzoom=${vz || 10}\n` : '';
    const settings = process.env.PLOTTER_SETTINGS ? `settings=${process.env.PLOTTER_SETTINGS}\n` : '';
    // PLOTTER_FISB=events.jsonl replays captured /fisb/events lines (one JSON object each)
    const fisbFile = process.env.PLOTTER_FISB;
    const fisbCfg = fisbFile ? `fisb=1\nfisb_stations=fisb_stations.js\nepoch=${Date.now() - 1000}\n` : '';
    const cfg = Buffer.from(`basemap=basemap.bin\ndb=${db}\nclassic=classic.html\nosm=osm\nchunks=chunks\naero=aero.bin\nobstacles=obstacles.bin\n${fisbCfg}${settings}${view}`);
    new Uint8Array(X.memory.buffer, X.config_buf(), cfg.length).set(cfg);
    X.init(cfg.length);
    X.resize(w, h, dpr);
    if (fisbFile) {
        const events = fs.readFileSync(fisbFile, 'utf8').trim().split('\n').map((l) => { try { return JSON.parse(l); } catch (e) { return {}; } });
        const last = Math.max(...events.map((e) => e.received_ms || 0));
        for (const e of events) {
            if (typeof e.hex !== 'string' || e.hex.length !== 1104) continue;
            new Uint8Array(X.memory.buffer, X.fisb_buf(), 1104).set(Buffer.from(e.hex, 'latin1'));
            X.fisb(1104, e.received_ms - last + Date.now());   /* as if received just now */
        }
    }
    const t0 = Date.now();
    const now = () => 1000 + Date.now() - t0;
    const settle = async (ms) => {
        const end = Date.now() + ms;
        do {
            X.frame(now());
            if (pending.size) await Promise.race([...pending, new Promise((r) => setTimeout(r, 30))]);
            else await new Promise((r) => setTimeout(r, 30));
        } while (Date.now() < end || pending.size);
    };
    await settle(base ? 2500 : 300);
    for (const a of actions) {
        const [k, v = ''] = a.split(':');
        const [p, q] = v.split(',').map(Number);
        if (k === 'zoom') X.wheel(w / 2, h / 2, -p * 300);
        else if (k === 'pan') { X.pointer(0, 1, w / 2, h / 2); X.pointer(1, 1, w / 2 + p, h / 2 + q); X.pointer(2, 1, w / 2 + p, h / 2 + q); }
        else if (k === 'click') { X.pointer(0, 1, p, q); X.pointer(2, 1, p, q); }
        else if (k === 'key') X.key(p, q || 0);   /* key:code or key:code,char (typing) */
        else if (k === 'wait') await settle(p);
        else if (k === 'bench') {   /* bench: time full redraws while dragging the map */
            const n = p || 20, t0 = process.hrtime.bigint();
            X.pointer(0, 1, w / 2, h / 2);
            for (let i = 1; i <= n; i++) { X.pointer(1, 1, w / 2 + (i % 2 ? 40 : -40), h / 2); X.frame(now()); }
            X.pointer(2, 1, w / 2, h / 2);
            const pan = Number(process.hrtime.bigint() - t0) / 1e6 / n;
            X.frame(now());   /* the full redraw after the drag */
            const t1 = process.hrtime.bigint();
            for (let i = 0; i < 5; i++) { X.wheel(w / 2, h / 2, 0); X.frame(now()); }
            console.log(`bench: ${pan.toFixed(1)} ms per panning frame, ${(Number(process.hrtime.bigint() - t1) / 1e6 / 5).toFixed(1)} ms per full redraw`);
        }
        await settle(100);
    }
    const tr = Date.now();
    for (let i = 0; i < 10; i++) { X.key(0); X.frame(now()); }
    const perFrame = (Date.now() - tr) / 10;
    const fbp = X.fb();
    png(out, new Uint8Array(X.memory.buffer, fbp, w * h * 4), w, h);
    console.log(`${out}: ${w}x${h}@${dpr}, ${(perFrame).toFixed(1)} ms per overlay frame, memory ${(X.memory.buffer.byteLength / 1048576).toFixed(1)} MB, ${stats.requests.length} requests`);
    const counts = {};
    for (const u of stats.requests) { const k = u.replace(/\/[0-9A-F]+\.js$/, '/<prefix>.js'); counts[k] = (counts[k] || 0) + 1; }
    console.log(JSON.stringify(counts));
    if (process.env.PLOTTER_INFO && X.info_text) { const m = new Uint8Array(X.memory.buffer); let p = X.info_text(), e = p; while (m[e]) e++; console.log('[info]', Buffer.from(m.subarray(p, e)).toString('latin1')); }
    if (process.env.PLOTTER_STATE && X.state_debug) { const m = new Uint8Array(X.memory.buffer); let p = X.state_debug(), e = p; while (m[e]) e++; console.log('[state]', Buffer.from(m.subarray(p, e)).toString('latin1')); }
}
main().catch((e) => { console.error(e); process.exit(1); });
