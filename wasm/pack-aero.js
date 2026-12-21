#!/usr/bin/env node
// Packs airspace, runways and airports for the WebAssembly plotter into
// html/aero.bin, and FAA obstacles into html/obstacles.bin.
//
//   node wasm/pack-aero.js [cache-dir]
//
// Sources (all public):
//   - Class B, C and D airspace from the FAA's Class_Airspace service
//     (FAA Aeronautical Information Services, ArcGIS open data), US only.
//   - Runways and airports worldwide from OurAirports (runways.csv,
//     airports.csv, public domain).
//   - Obstacles 200 ft and taller from the FAA's Digital Obstacle File
//     (DAILY_DOF_DAT.ZIP, FAA Aeronautical Information Services), US only.
// Downloads are kept in cache-dir (default: a "aero-cache" folder next to this
// script) so a rerun does not fetch them again; delete it to refresh.
//
// aero.bin layout, little endian:
//   "AER2", u32 airspace count, u32 runway count, u32 airport count
//   airspace: u8 class (0 B, 1 C, 2 D), u8 name length, name,
//             s16 floor, s16 ceiling (hundreds of feet MSL; -1 surface),
//             u16 ring count, per ring u16 point count and s32 lon, lat (1e-5 deg) per point
//   runway:   s32 lat1, lon1, lat2, lon2 (1e-5 deg), u16 width ft, u16 length ft,
//             u8 flags (1 hard surface, 2 lighted), 4 + 4 bytes end idents (space padded),
//             u16 airport index
//   airport:  s32 lat, lon (1e-5 deg), s16 elevation ft, u8 ident length, ident,
//             u8 name length, name
//
// obstacles.bin layout, little endian:
//   "OBS1", u32 cell count, then per 1-degree cell: s16 south, s16 west (deg),
//   u32 obstacle count, and per obstacle u16 x, u16 y (1/65536 of the cell from
//   its south-west corner), u16 height above ground ft, u16 height above sea ft,
//   u8 flags (low 3 bits type: 0 other, 1 tower, 2 wind turbine, 3 building,
//   4 stack, 5 power line tower, 6 pole, 7 tank; 8 lighted)
'use strict';
const fs = require('fs');
const path = require('path');

// names in plain ASCII, as the map's font has it: "Benito Juárez" -> "Benito Juarez", not "Benito Jurez"
const ascii = (s) => s.normalize('NFKD').replace(/[\u0300-\u036f]/g, '').replace(/[\u2010-\u2015]/g, '-').replace(/[\u2018\u2019]/g, "'")
    .replace(/[\u201c\u201d]/g, '"').replace(/ß/g, 'ss').replace(/[ðđ]/g, 'd').replace(/[ÐĐ]/g, 'D').replace(/þ/g, 'th').replace(/Þ/g, 'Th').replace(/æ/g, 'ae').replace(/Æ/g, 'Ae').replace(/ı/g, 'i').replace(/[Øø]/g, (c) => (c === 'Ø' ? 'O' : 'o')).replace(/[Łł]/g, (c) => (c === 'Ł' ? 'L' : 'l')).replace(/[^\x20-\x7e]/g, '');
const cache = process.argv[2] || path.join(__dirname, 'aero-cache');
const out = path.join(__dirname, '..', 'html', 'aero.bin');
const AIRSPACE = 'https://services6.arcgis.com/ssFJjBXIUyZDrSYZ/arcgis/rest/services/Class_Airspace/FeatureServer/0/query';
const RUNWAYS = 'https://davidmegginson.github.io/ourairports-data/runways.csv';
const AIRPORTS = 'https://davidmegginson.github.io/ourairports-data/airports.csv';
const DOF = 'https://aeronav.faa.gov/Obst_Data/DAILY_DOF_DAT.ZIP';
const obstOut = path.join(__dirname, '..', 'html', 'obstacles.bin');

async function getBin(url, file) {
    const f = path.join(cache, file);
    if (fs.existsSync(f)) return fs.readFileSync(f);
    const r = await fetch(url, { headers: { 'User-Agent': 'tar1090x-pack-aero' } });
    if (!r.ok) throw new Error(`${url}: HTTP ${r.status}`);
    const b = Buffer.from(await r.arrayBuffer());
    fs.mkdirSync(cache, { recursive: true });
    fs.writeFileSync(f, b);
    return b;
}

// the first file in a zip archive (stored or deflated)
function unzipFirst(zip, want) {
    const zlib = require('zlib');
    let o = 0;
    while (o + 30 <= zip.length && zip.readUInt32LE(o) === 0x04034b50) {
        const method = zip.readUInt16LE(o + 8), csize = zip.readUInt32LE(o + 18);
        const nlen = zip.readUInt16LE(o + 26), xlen = zip.readUInt16LE(o + 28);
        const name = zip.toString('latin1', o + 30, o + 30 + nlen), d = o + 30 + nlen + xlen;
        if (want.test(name)) {
            const raw = zip.subarray(d, d + csize);
            return method === 0 ? raw : zlib.inflateRawSync(raw);
        }
        o = d + csize;
    }
    throw new Error('no ' + want + ' in the zip');
}

function obstacles(dat) {
    const types = [[/WINDMILL|WIND TURBINE/, 2], [/T-L TWR/, 5], [/TOWER|TWR/, 1], [/BLDG|BUILDING/, 3], [/STACK/, 4], [/POLE/, 6], [/TANK/, 7]];
    const cells = new Map();
    let n = 0;
    for (const line of dat.toString('latin1').split(/\r?\n/)) {
        if (line.length < 96 || !/^\d\d-\d/.test(line)) continue;
        const agl = +line.slice(83, 88), amsl = +line.slice(89, 94);
        if (!(agl >= 200)) continue;
        const dm = (s, neg) => { const v = +s.slice(0, s.length - 10) + +s.slice(-9, -7) / 60 + +s.slice(-6, -1) / 3600; return /[SW]$/.test(s) ? -v : v; };
        const lat = dm(line.slice(35, 47).trim()), lon = dm(line.slice(48, 61).trim());
        if (!isFinite(lat) || !isFinite(lon)) continue;
        const type = line.slice(62, 80).trim();
        let t = 0;
        for (const [re, v] of types) if (re.test(type)) { t = v; break; }
        const lit = line[95] !== 'N' && line[95] !== 'U';
        const s = Math.floor(lat), w = Math.floor(lon), k = s * 1000 + w;
        if (!cells.has(k)) cells.set(k, { s, w, o: [] });
        cells.get(k).o.push([Math.min(65535, Math.round((lon - w) * 65536)), Math.min(65535, Math.round((lat - s) * 65536)), agl, amsl, t | (lit ? 8 : 0)]);
        n++;
    }
    const parts = [Buffer.from('OBS1')], h = Buffer.alloc(4);
    h.writeUInt32LE(cells.size); parts.push(h);
    for (const c of cells.values()) {
        const b = Buffer.alloc(8 + c.o.length * 9);
        b.writeInt16LE(c.s, 0); b.writeInt16LE(c.w, 2); b.writeUInt32LE(c.o.length, 4);
        c.o.forEach((r, i) => { const q = 8 + i * 9; b.writeUInt16LE(r[0], q); b.writeUInt16LE(r[1], q + 2); b.writeUInt16LE(Math.min(r[2], 65535), q + 4); b.writeUInt16LE(Math.min(r[3], 65535), q + 6); b.writeUInt8(r[4], q + 8); });
        parts.push(b);
    }
    const all = Buffer.concat(parts);
    fs.writeFileSync(obstOut, all);
    console.log(`obstacles.bin: ${n} obstacles in ${cells.size} cells, ${(all.length / 1024).toFixed(0)} KiB`);
}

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
    // the airports these runways belong to
    const arows = csvRows(await get(AIRPORTS, 'airports.csv'));
    const ah = arows.shift(), ac = (n) => ah.indexOf(n);
    const A = Object.fromEntries(['ident', 'type', 'name', 'latitude_deg', 'longitude_deg', 'elevation_ft'].map((n) => [n, ac(n)]));
    const byIdent = new Map(arows.map((r) => [r[A.ident], r]));
    const apIndex = new Map(), aps = [];
    const rwyAp = rwys.map((r) => {
        const id = r[col('airport_ident')], a = byIdent.get(id);
        if (!a) return 0xffff;
        if (!apIndex.has(id)) { apIndex.set(id, aps.length); aps.push(a); }
        return apIndex.get(id);
    });
    if (aps.length > 65535) throw new Error('too many airports');

    parts.push(Buffer.from('AER2'));
    const cnt = Buffer.alloc(12); cnt.writeUInt32LE(feats.length, 0); cnt.writeUInt32LE(rwys.length, 4); cnt.writeUInt32LE(aps.length, 8); parts.push(cnt);
    let pts = 0;
    for (const f of feats) {
        const p = f.properties;
        u8('BCD'.indexOf(p.CLASS));
        const name = Buffer.from(ascii(String(p.NAME || '')).slice(0, 60), 'latin1');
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
    rwys.forEach((r, ri) => {
        s32(+r[H.le_latitude_deg]); s32(+r[H.le_longitude_deg]); s32(+r[H.he_latitude_deg]); s32(+r[H.he_longitude_deg]);
        u16(Math.min(+r[H.width_ft] || 75, 65535)); u16(Math.min(+r[H.length_ft], 65535));
        u8((/ASP|CON|PEM|BIT|ASF|TAR|PAV/i.test(r[H.surface]) ? 1 : 0) | (r[H.lighted] === '1' ? 2 : 0));
        parts.push(Buffer.from((r[H.le_ident] + '    ').slice(0, 4), 'latin1'), Buffer.from((r[H.he_ident] + '    ').slice(0, 4), 'latin1'));
        u16(rwyAp[ri]);
    });
    for (const a of aps) {
        s32(+a[A.latitude_deg]); s32(+a[A.longitude_deg]); s16(Math.max(-1000, Math.min(30000, Math.round(+a[A.elevation_ft] || 0))));
        const id = Buffer.from(a[A.ident].replace(/[^\x20-\x7e]/g, '').slice(0, 8), 'latin1');
        // whole names (the longest is 71 characters): the plotter and the board shorten them where they draw them
        const nm = Buffer.from(ascii(a[A.name]).replace(/ (International )?Airport$/, '').slice(0, 72), 'latin1');
        u8(id.length); parts.push(id); u8(nm.length); parts.push(nm);
    }
    const all = Buffer.concat(parts);
    fs.writeFileSync(out, all);
    console.log(`aero.bin: ${feats.length} airspace areas (${pts} points), ${rwys.length} runways, ${aps.length} airports, ${(all.length / 1024).toFixed(0)} KiB`);
    obstacles(unzipFirst(await getBin(DOF, 'DAILY_DOF_DAT.ZIP'), /DOF\.DAT$/i));
})().catch((e) => { console.error(e); process.exit(1); });
