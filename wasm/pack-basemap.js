#!/usr/bin/env node
// Packs Natural Earth GeoJSON (public domain) and the US ARTCC boundaries into
// html/basemap.bin, the self-contained base map drawn by html/plotter.wasm.
//
//   node wasm/pack-basemap.js <natural-earth-geojson-dir> [out.bin]
//
// The Natural Earth files are not committed (12 MB); the packed output is.
// Needed: ne_110m_land, ne_50m_land, ne_50m_lakes, ne_50m_admin_0_boundary_lines_land,
// ne_50m_admin_1_states_provinces_lines, ne_10m_populated_places_simple, ne_10m_airports
// from https://github.com/nvkelso/natural-earth-vector/tree/master/geojson
//
// Format (little endian), coordinates are Web Mercator in a 2^24 world square:
//   "BMAP" u32 version u32 layerCount, then per layer:
//   u8 id, u8 kind (1 area, 2 line, 3 point), u32 byteLength, payload
//   area/line payload: varint featureCount, per feature:
//       u8 minZoom*10, varint ringCount, per ring: varint n, n zigzag-delta (x, y)
//   point payload: varint count, per point: varint x, varint y, u8 rank, u8 minZoom*10,
//       u8 nameLength, name (ASCII)
'use strict';
const fs = require('fs');
const path = require('path');

const neDir = process.argv[2];
const outPath = process.argv[3] || path.join(__dirname, '..', 'html', 'basemap.bin');
if (!neDir) {
    console.error('usage: node wasm/pack-basemap.js <natural-earth-geojson-dir> [out.bin]');
    process.exit(1);
}
const WORLD = 1 << 24;
const LIMIT = 85.05112878;

function merc(lon, lat) {
    lat = Math.max(-LIMIT, Math.min(LIMIT, lat));
    const s = Math.sin(lat * Math.PI / 180);
    const x = (lon + 180) / 360;
    const y = 0.5 - Math.log((1 + s) / (1 - s)) / (4 * Math.PI);
    return [Math.round(x * WORLD), Math.round(y * WORLD)];
}

class Writer {
    constructor() { this.buf = Buffer.alloc(1 << 20); this.n = 0; }
    grow(k) {
        if (this.n + k <= this.buf.length) return;
        const b = Buffer.alloc(Math.max(this.buf.length * 2, this.n + k));
        this.buf.copy(b, 0, 0, this.n);
        this.buf = b;
    }
    u8(v) { this.grow(1); this.buf[this.n++] = v; }
    u32(v) { this.grow(4); this.buf.writeUInt32LE(v >>> 0, this.n); this.n += 4; }
    varint(v) {
        if (v < 0) throw new Error('negative varint ' + v);
        while (v >= 0x80) { this.u8((v & 0x7f) | 0x80); v = Math.floor(v / 128); }
        this.u8(v);
    }
    zigzag(v) { this.varint(v < 0 ? -2 * v - 1 : 2 * v); }
    bytes(b) { this.grow(b.length); b.copy ? b.copy(this.buf, this.n) : this.buf.set(b, this.n); this.n += b.length; }
    done() { return this.buf.subarray(0, this.n); }
}

const load = (file) => JSON.parse(fs.readFileSync(file, 'utf8')).features.filter((f) => f.geometry);
const ne = (name) => load(path.join(neDir, name + '.geojson'));

function ascii(s) {
    return String(s || '').normalize('NFD').replace(/[̀-ͯ]/g, '').replace(/[^\x20-\x7e]/g, '').trim();
}

// Projected ring with consecutive duplicates removed.
function projectRing(coords) {
    const out = [];
    for (const [lon, lat] of coords) {
        const p = merc(lon, lat);
        const last = out[out.length - 1];
        if (!last || last[0] !== p[0] || last[1] !== p[1]) out.push(p);
    }
    return out;
}

function signedArea(r) {
    let a = 0;
    for (let i = 0, j = r.length - 1; i < r.length; j = i++) a += (r[j][0] - r[i][0]) * (r[j][1] + r[i][1]);
    return a;
}

// Outer rings get one orientation and holes the other, so the plotter's signed
// coverage accumulation cancels holes regardless of the source winding.
function orient(ring, outer) {
    const a = signedArea(ring);
    if ((a > 0) !== outer) ring.reverse();
    return ring;
}

function areaRings(geom) {
    const polys = geom.type === 'Polygon' ? [geom.coordinates] : geom.type === 'MultiPolygon' ? geom.coordinates : [];
    const rings = [];
    for (const poly of polys) {
        poly.forEach((ring, i) => {
            const r = projectRing(ring);
            if (r.length >= 3) rings.push(orient(r, i === 0));
        });
    }
    return rings;
}

function lineRings(geom) {
    const lines = geom.type === 'LineString' ? [geom.coordinates]
        : geom.type === 'MultiLineString' ? geom.coordinates
        : geom.type === 'Polygon' ? geom.coordinates
        : geom.type === 'MultiPolygon' ? geom.coordinates.flat() : [];
    return lines.map(projectRing).filter((r) => r.length >= 2);
}

function writeShapes(features, ringsOf, minZoomOf) {
    const w = new Writer();
    const kept = features.map((f) => ({ rings: ringsOf(f.geometry), z: minZoomOf(f) })).filter((f) => f.rings.length);
    w.varint(kept.length);
    let pts = 0;
    for (const f of kept) {
        w.u8(Math.max(0, Math.min(255, Math.round(f.z * 10))));
        w.varint(f.rings.length);
        for (const r of f.rings) {
            w.varint(r.length);
            let px = 0, py = 0;
            for (const [x, y] of r) { w.zigzag(x - px); w.zigzag(y - py); px = x; py = y; }
            pts += r.length;
        }
    }
    return { data: w.done(), count: kept.length, pts };
}

function writePoints(points) {
    const w = new Writer();
    w.varint(points.length);
    for (const p of points) {
        const [x, y] = merc(p.lon, p.lat);
        w.varint(x); w.varint(y);
        w.u8(Math.max(0, Math.min(255, p.rank)));
        w.u8(Math.max(0, Math.min(255, Math.round(p.z * 10))));
        const name = Buffer.from(p.name.slice(0, 40), 'latin1');
        w.u8(name.length);
        w.bytes(name);
    }
    return { data: w.done(), count: points.length, pts: points.length };
}

const num = (v, d) => (typeof v === 'number' && isFinite(v) ? v : d);
const layers = [];
const add = (id, kind, name, r) => { layers.push({ id, kind, name, ...r }); };

add(1, 1, 'land 1:110m', writeShapes(ne('ne_110m_land'), areaRings, () => 0));
add(2, 1, 'land 1:50m', writeShapes(ne('ne_50m_land'), areaRings, () => 0));
add(3, 1, 'lakes 1:50m', writeShapes(ne('ne_50m_lakes'), areaRings, (f) => num(f.properties.min_zoom, 2)));
add(4, 2, 'country borders', writeShapes(ne('ne_50m_admin_0_boundary_lines_land'), lineRings, (f) => num(f.properties.MIN_ZOOM, 0)));
add(5, 2, 'states/provinces', writeShapes(ne('ne_50m_admin_1_states_provinces_lines'), lineRings,
    (f) => (f.properties.ADM0_A3 === 'USA' || f.properties.ADM0_A3 === 'CAN') ? 2 : num(f.properties.MIN_ZOOM, 4)));
add(6, 2, 'US ARTCC', writeShapes(load(path.join(__dirname, '..', 'html', 'geojson', 'US_ARTCC_boundaries.geojson')), lineRings, () => 4));

// Cities: rank 0 is most important. Zoom thresholds follow scalerank so the map
// thins itself out; the plotter also drops labels that would overlap.
const cities = ne('ne_10m_populated_places_simple').map((f) => {
    const p = f.properties;
    const [lon, lat] = f.geometry.coordinates;
    const rank = num(p.scalerank, 10);
    const capital = /Admin-0 capital/.test(p.featurecla || '') ? 1 : 0;
    return { lon, lat, rank: rank * 2 - capital, z: Math.max(2, rank * 0.75 + 2.5 - capital), name: ascii(p.nameascii || p.name) };
}).filter((c) => c.name).sort((a, b) => a.rank - b.rank);
add(7, 3, 'cities', writePoints(cities));

const airports = ne('ne_10m_airports').map((f) => {
    const p = f.properties;
    const [lon, lat] = f.geometry.coordinates;
    const rank = num(p.scalerank, 9) + (p.type === 'major' ? 0 : p.type === 'mid' ? 1 : 2);
    const code = ascii(p.gps_code || p.iata_code || p.abbrev);
    return { lon, lat, rank, z: Math.max(5, rank * 0.5 + 3.5), name: code };
}).filter((a) => a.name).sort((a, b) => a.rank - b.rank);
add(8, 3, 'airports', writePoints(airports));

const out = new Writer();
out.bytes(Buffer.from('BMAP'));
out.u32(1);
out.u32(layers.length);
for (const l of layers) {
    out.u8(l.id); out.u8(l.kind); out.u32(l.data.length); out.bytes(l.data);
    console.log(`${l.name.padEnd(18)} ${String(l.count).padStart(6)} features ${String(l.pts).padStart(7)} points ${String(l.data.length).padStart(8)} bytes`);
}
fs.writeFileSync(outPath, out.done());
console.log(`${outPath}: ${out.n} bytes`);
