#!/usr/bin/env node
// Packs airspace and runways for the WebAssembly plotter into html/aero.bin.
//
//   node wasm/pack-aero.js [cache-dir]
//
// Sources (both public):
//   - Class B, C and D airspace from the FAA's Class_Airspace service
//     (FAA Aeronautical Information Services, ArcGIS open data), US only.
//   - Runways worldwide from OurAirports (runways.csv, public domain).
// Downloads are kept in cache-dir (default: a "aero-cache" folder next to this
// script) so a rerun does not fetch them again; delete it to refresh.
//
// Layout, little endian:
//   "AER1", u32 airspace count, u32 runway count
//   airspace: u8 class (0 B, 1 C, 2 D), u8 name length, name,
//             s16 floor, s16 ceiling (hundreds of feet MSL; -1 surface),
//             u16 ring count, per ring u16 point count and s32 lon, lat (1e-5 deg) per point
//   runway:   s32 lat1, lon1, lat2, lon2 (1e-5 deg), u16 width ft, u16 length ft,
//             u8 flags (1 hard surface, 2 lighted), 4 + 4 bytes end idents (space padded)
'use strict';
const fs = require('fs');
const path = require('path');

const cache = process.argv[2] || path.join(__dirname, 'aero-cache');
const out = path.join(__dirname, '..', 'html', 'aero.bin');
const AIRSPACE = 'https://services6.arcgis.com/ssFJjBXIUyZDrSYZ/arcgis/rest/services/Class_Airspace/FeatureServer/0/query';
const RUNWAYS = 'https://davidmegginson.github.io/ourairports-data/runways.csv';

async function get(url, file) {
    const f = path.join(cache, file);
    if (fs.existsSync(f)) return fs.readFileSync(f, 'utf8');
    const r = await fetch(url, { headers: { 'User-Agent': 'tar1090x-pack-aero' } });
    if (!r.ok) throw new Error(`${url}: HTTP ${r.status}`);
    const t = await r.text();
    fs.mkdirSync(cache, { recursive: true });
    fs.writeFileSync(f, t);
    return t;
}

async function airspace() {
    const feats = [];
    for (let off = 0; ; off += 200) {
        const q = new URLSearchParams({
            where: "CLASS IN ('B','C','D')", outFields: 'NAME,CLASS,UPPER_VAL,UPPER_UOM,UPPER_CODE,LOWER_VAL,LOWER_UOM,LOWER_CODE',
            resultOffset: String(off), resultRecordCount: '200', maxAllowableOffset: '0.002', geometryPrecision: '5', outSR: '4326', f: 'geojson',
        });
        const j = JSON.parse(await get(`${AIRSPACE}?${q}`, `airspace_${off}.json`));
        feats.push(...j.features);
        if (j.features.length < 200) break;
    }
    return feats;
}

// hundreds of feet MSL; -1 for the surface. Values are given in feet (or flight levels).
function level(val, uom, code) {
    if (code === 'SFC' || val === null || val === undefined || val <= 0) return -1;
    let ft = uom === 'FL' ? val * 100 : val;
    if (code === 'AGL') ft = Math.max(ft, 0);   // rare for B/C/D; kept as given
    return Math.round(ft / 100);
}

function csvRows(text) {
    const rows = [];
    for (const line of text.split(/\r?\n/)) {
        if (!line) continue;
        const f = []; let cur = '', q = false;
        for (let i = 0; i < line.length; i++) {
            const c = line[i];
            if (q) { if (c === '"' && line[i + 1] === '"') { cur += '"'; i++; } else if (c === '"') q = false; else cur += c; }
            else if (c === '"') q = true; else if (c === ',') { f.push(cur); cur = ''; } else cur += c;
        }
        f.push(cur);
        rows.push(f);
    }
    return rows;
}

(async () => {
    const parts = [];
    const u8 = (v) => { const b = Buffer.alloc(1); b.writeUInt8(v); parts.push(b); };
    const u16 = (v) => { const b = Buffer.alloc(2); b.writeUInt16LE(v); parts.push(b); };
    const s16 = (v) => { const b = Buffer.alloc(2); b.writeInt16LE(v); parts.push(b); };
    const s32 = (v) => { const b = Buffer.alloc(4); b.writeInt32LE(Math.round(v * 1e5)); parts.push(b); };

    const feats = (await airspace()).filter((f) => f.geometry && /^[BCD]$/.test(f.properties.CLASS));
    const rows = csvRows(await get(RUNWAYS, 'runways.csv'));
    const head = rows.shift(), col = (n) => head.indexOf(n);
    const H = Object.fromEntries(['length_ft', 'width_ft', 'surface', 'lighted', 'closed', 'le_ident', 'le_latitude_deg', 'le_longitude_deg',
        'he_ident', 'he_latitude_deg', 'he_longitude_deg'].map((n) => [n, col(n)]));
    const rwys = rows.filter((r) => r[H.closed] !== '1' && +r[H.length_ft] >= 1000 && !/^H/.test(r[H.le_ident])
        && r[H.le_latitude_deg] && r[H.le_longitude_deg] && r[H.he_latitude_deg] && r[H.he_longitude_deg]
        && !/WATER/i.test(r[H.surface]));

    parts.push(Buffer.from('AER1'));
    const cnt = Buffer.alloc(8); cnt.writeUInt32LE(feats.length, 0); cnt.writeUInt32LE(rwys.length, 4); parts.push(cnt);
    let pts = 0;
    for (const f of feats) {
        const p = f.properties;
        u8('BCD'.indexOf(p.CLASS));
        const name = Buffer.from(String(p.NAME || '').replace(/[^\x20-\x7e]/g, '').slice(0, 60), 'latin1');
        u8(name.length); parts.push(name);
        s16(level(p.LOWER_VAL, p.LOWER_UOM, p.LOWER_CODE));
        s16(level(p.UPPER_VAL, p.UPPER_UOM, p.UPPER_CODE));
        const polys = f.geometry.type === 'MultiPolygon' ? f.geometry.coordinates : [f.geometry.coordinates];
        const rings = polys.flat(1).filter((r) => r.length >= 3);
        u16(rings.length);
        for (const r of rings) {
            u16(Math.min(r.length, 65535));
            for (const [lon, lat] of r.slice(0, 65535)) { s32(lon); s32(lat); pts++; }
        }
    }
    for (const r of rwys) {
        s32(+r[H.le_latitude_deg]); s32(+r[H.le_longitude_deg]); s32(+r[H.he_latitude_deg]); s32(+r[H.he_longitude_deg]);
        u16(Math.min(+r[H.width_ft] || 75, 65535)); u16(Math.min(+r[H.length_ft], 65535));
        u8((/ASP|CON|PEM|BIT|ASF|TAR|PAV/i.test(r[H.surface]) ? 1 : 0) | (r[H.lighted] === '1' ? 2 : 0));
        parts.push(Buffer.from((r[H.le_ident] + '    ').slice(0, 4), 'latin1'), Buffer.from((r[H.he_ident] + '    ').slice(0, 4), 'latin1'));
    }
    const all = Buffer.concat(parts);
    fs.writeFileSync(out, all);
    console.log(`aero.bin: ${feats.length} airspace areas (${pts} points), ${rwys.length} runways, ${(all.length / 1024).toFixed(0)} KiB`);
})().catch((e) => { console.error(e); process.exit(1); });
