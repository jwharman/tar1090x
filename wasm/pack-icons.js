#!/usr/bin/env node
// Converts the SVG aircraft shapes and type tables in html/markers.js into
// wasm/plotter/icons_data.h: flattened polygons in icon pixels (1/64 px units,
// origin at the icon centre, nose up) plus the type/category lookup tables, so
// the WebAssembly plotter can rasterize every icon itself.
//
//   node wasm/pack-icons.js
'use strict';
const fs = require('fs');
const path = require('path');
const vm = require('vm');

const html = path.join(__dirname, '..', 'html');
const outPath = path.join(__dirname, 'plotter', 'icons_data.h');
const UNIT = 64;          // fixed point: 1/64 px
const TOL = 0.04;         // flattening tolerance in px at scale 1

// ---- load markers.js without a browser ------------------------------------
const src = fs.readFileSync(path.join(html, 'markers.js'), 'utf8').split('function getBaseMarker')[0];
const ctx = {};
vm.createContext(ctx);
vm.runInContext(src.replace(/^(let|const) (\w+) =/gm, 'globalThis.$2 ='), ctx);
const { shapes, TypeDesignatorIcons, TypeDescriptionIcons, CategoryIcons } = ctx;

// ---- affine helpers --------------------------------------------------------
const mul = (a, b) => [a[0] * b[0] + a[2] * b[1], a[1] * b[0] + a[3] * b[1], a[0] * b[2] + a[2] * b[3],
    a[1] * b[2] + a[3] * b[3], a[0] * b[4] + a[2] * b[5] + a[4], a[1] * b[4] + a[3] * b[5] + a[5]];
const apply = (m, x, y) => [m[0] * x + m[2] * y + m[4], m[1] * x + m[3] * y + m[5]];

function parseTransform(t) {
    let m = [1, 0, 0, 1, 0, 0];
    const re = /(\w+)\s*\(([^)]*)\)/g;
    let r;
    while ((r = re.exec(t || ''))) {
        const a = r[2].split(/[\s,]+/).filter(Boolean).map(Number);
        let n;
        if (r[1] === 'scale') n = [a[0], 0, 0, a.length > 1 ? a[1] : a[0], 0, 0];
        else if (r[1] === 'translate') n = [1, 0, 0, 1, a[0], a[1] || 0];
        else if (r[1] === 'rotate') {
            const c = Math.cos(a[0] * Math.PI / 180), s = Math.sin(a[0] * Math.PI / 180);
            const cx = a[1] || 0, cy = a[2] || 0;
            n = mul(mul([1, 0, 0, 1, cx, cy], [c, s, -s, c, 0, 0]), [1, 0, 0, 1, -cx, -cy]);
        } else if (r[1] === 'matrix') n = a;
        else throw new Error('transform ' + r[1]);
        m = mul(m, n);
    }
    return m;
}

// ---- SVG path flattening ---------------------------------------------------
// Returns [{pts: [[x,y]...], closed}] in user units; tol is in user units.
function flattenPath(d, tol) {
    const re = /\s*,?\s*([MmLlHhVvCcSsQqTtAaZz]|[+-]?(?:\d*\.\d+|\d+\.?\d*)(?:[eE][+-]?\d+)?)/y;
    let i = 0;
        // arc flags may be written without separators ("a1 1 0 011 1"), so tokens are
    // read lazily: numbers normally, single digits where a flag is expected.
    const peek = () => { re.lastIndex = i; const m = re.exec(d); return m ? m[1] : null; };
    const next = () => { re.lastIndex = i; const m = re.exec(d); if (!m) throw new Error('bad path at ' + i + ': ' + d.slice(i, i + 20)); i = re.lastIndex; return m[1]; };
    const num = () => { const t = next(); if (isCmd(t)) throw new Error('expected number, got ' + t); return +t; };
    const flag = () => { while (/[\s,]/.test(d[i])) i++; const c = d[i++]; if (c !== '0' && c !== '1') throw new Error('bad flag ' + c); return +c; };
    const isNum = () => { const t = peek(); return t !== null && !isCmd(t); };
    const isCmd = (t) => /^[MmLlHhVvCcSsQqTtAaZz]$/.test(t);

    const subs = [];
    let cur = null, x = 0, y = 0, sx = 0, sy = 0, lcx = 0, lcy = 0, lq = null, cmd = '';
    const moveTo = (nx, ny) => { cur = { pts: [[nx, ny]], closed: false }; subs.push(cur); x = sx = nx; y = sy = ny; };
    const lineTo = (nx, ny) => { if (!cur) moveTo(x, y); cur.pts.push([nx, ny]); x = nx; y = ny; };
    const steps = (len) => Math.max(1, Math.min(48, Math.ceil(Math.sqrt(len / tol) / 2)));
    const cubic = (x1, y1, x2, y2, x3, y3) => {
        const x0 = x, y0 = y;
        const n = steps(Math.hypot(x1 - x0, y1 - y0) + Math.hypot(x2 - x1, y2 - y1) + Math.hypot(x3 - x2, y3 - y2));
        for (let k = 1; k <= n; k++) {
            const t = k / n, u = 1 - t;
            lineTo(u * u * u * x0 + 3 * u * u * t * x1 + 3 * u * t * t * x2 + t * t * t * x3,
                u * u * u * y0 + 3 * u * u * t * y1 + 3 * u * t * t * y2 + t * t * t * y3);
        }
        lcx = x2; lcy = y2;
    };
    const quad = (x1, y1, x2, y2) => {
        const x0 = x, y0 = y;
        const n = steps(Math.hypot(x1 - x0, y1 - y0) + Math.hypot(x2 - x1, y2 - y1));
        for (let k = 1; k <= n; k++) {
            const t = k / n, u = 1 - t;
            lineTo(u * u * x0 + 2 * u * t * x1 + t * t * x2, u * u * y0 + 2 * u * t * y1 + t * t * y2);
        }
        lq = [x1, y1];
    };
    const arc = (rx, ry, rot, large, sweep, x2, y2) => {
        // SVG 1.1 implementation notes F.6.5: endpoint -> centre parameterization
        const x1 = x, y1 = y;
        if (rx === 0 || ry === 0) { lineTo(x2, y2); return; }
        rx = Math.abs(rx); ry = Math.abs(ry);
        const phi = rot * Math.PI / 180, c = Math.cos(phi), s = Math.sin(phi);
        const dx = (x1 - x2) / 2, dy = (y1 - y2) / 2;
        const xp = c * dx + s * dy, yp = -s * dx + c * dy;
        const lam = (xp * xp) / (rx * rx) + (yp * yp) / (ry * ry);
        if (lam > 1) { rx *= Math.sqrt(lam); ry *= Math.sqrt(lam); }
        let num_ = rx * rx * ry * ry - rx * rx * yp * yp - ry * ry * xp * xp;
        const den = rx * rx * yp * yp + ry * ry * xp * xp;
        let k = Math.sqrt(Math.max(0, num_ / den));
        if (large === sweep) k = -k;
        const cxp = k * rx * yp / ry, cyp = -k * ry * xp / rx;
        const cx = c * cxp - s * cyp + (x1 + x2) / 2, cy = s * cxp + c * cyp + (y1 + y2) / 2;
        const ang = (ux, uy, vx, vy) => Math.atan2(ux * vy - uy * vx, ux * vx + uy * vy);
        const t1 = ang(1, 0, (xp - cxp) / rx, (yp - cyp) / ry);
        let dt = ang((xp - cxp) / rx, (yp - cyp) / ry, (-xp - cxp) / rx, (-yp - cyp) / ry);
        if (!sweep && dt > 0) dt -= 2 * Math.PI;
        if (sweep && dt < 0) dt += 2 * Math.PI;
        const n = Math.max(2, Math.min(64, Math.ceil(Math.abs(dt) * Math.sqrt(Math.max(rx, ry) / tol) / 2)));
        for (let j = 1; j <= n; j++) {
            const t = t1 + dt * j / n;
            const ex = rx * Math.cos(t), ey = ry * Math.sin(t);
            if (j === n) lineTo(x2, y2); else lineTo(c * ex - s * ey + cx, s * ex + c * ey + cy);
        }
    };

    while (true) {
        const t = peek();
        if (t === null) break;
        if (isCmd(t)) { cmd = next(); }
        else if (!cmd) throw new Error('path starts with a number');
        const rel = cmd === cmd.toLowerCase();
        const ox = rel ? x : 0, oy = rel ? y : 0;
        const C = cmd.toUpperCase();
        if (C !== 'C' && C !== 'S') { lcx = NaN; }
        if (C !== 'Q' && C !== 'T') { lq = null; }
        switch (C) {
        case 'M': { const nx = num() + ox, ny = num() + oy; moveTo(nx, ny); cmd = rel ? 'l' : 'L'; break; }
        case 'L': lineTo(num() + ox, num() + oy); break;
        case 'H': lineTo(num() + ox, y); break;
        case 'V': lineTo(x, num() + oy); break;
        case 'C': { const a = [num() + ox, num() + oy, num() + ox, num() + oy, num() + ox, num() + oy]; cubic(...a); break; }
        case 'S': {
            const x1 = isNaN(lcx) ? x : 2 * x - lcx, y1 = isNaN(lcx) ? y : 2 * y - lcy;
            const a = [num() + ox, num() + oy, num() + ox, num() + oy]; cubic(x1, y1, ...a); break;
        }
        case 'Q': { const a = [num() + ox, num() + oy, num() + ox, num() + oy]; quad(...a); break; }
        case 'T': {
            const x1 = lq ? 2 * x - lq[0] : x, y1 = lq ? 2 * y - lq[1] : y;
            quad(x1, y1, num() + ox, num() + oy); break;
        }
        case 'A': {
            const rx = num(), ry = num(), rot = num(), la = flag(), sw = flag();
            arc(rx, ry, rot, la, sw, num() + ox, num() + oy); break;
        }
        case 'Z':
            if (cur) { cur.closed = true; x = sx; y = sy; cur = null; }
            cmd = '';
            break;
        }
        if (C === 'Z' && isNum()) throw new Error('number after Z');
    }
    return subs;
}

// Douglas-Peucker on a polyline; keeps endpoints.
function simplify(pts, eps) {
    if (pts.length < 3) return pts;
    const keep = new Uint8Array(pts.length);
    keep[0] = keep[pts.length - 1] = 1;
    const stack = [[0, pts.length - 1]];
    while (stack.length) {
        const [a, b] = stack.pop();
        const [ax, ay] = pts[a], [bx, by] = pts[b];
        const dx = bx - ax, dy = by - ay, L = Math.hypot(dx, dy);
        let best = -1, bd = eps;
        for (let k = a + 1; k < b; k++) {
            // closed rings end where they start: measure from that point instead
            const dd = L < 1e-9 ? Math.hypot(pts[k][0] - ax, pts[k][1] - ay)
                : Math.abs((pts[k][0] - ax) * dy - (pts[k][1] - ay) * dx) / L;
            if (dd > bd) { bd = dd; best = k; }
        }
        if (best >= 0) { keep[best] = 1; stack.push([a, best], [best, b]); }
    }
    return pts.filter((_, k) => keep[k]);
}

// ---- convert every shape --------------------------------------------------
const names = Object.keys(shapes);
const fallback = 'ground_square';
const pts = [];         // flat int16 x,y
const rings = [];       // [start pair index, count, closed]
const table = [];
let totalPts = 0;

for (const name of names) {
    let s = shapes[name];
    if (s.svg || !s.path) s = shapes[fallback];   // raw <svg> ground icons -> square
    const vb = s.viewBox.split(/[\s,]+/).map(Number);
    let sx = s.w / vb[2], sy = s.h / vb[3], ox = 0, oy = 0;
    if (!s.noAspect) {
        const k = Math.min(sx, sy);
        ox = (s.w - vb[2] * k) / 2; oy = (s.h - vb[3] * k) / 2;
        sx = sy = k;
    }
    // user units -> px, centred on the icon
    const view = [sx, 0, 0, sy, -vb[0] * sx + ox - s.w / 2, -vb[1] * sy + oy - s.h / 2];
    const m = mul(view, parseTransform(s.transform));
    const unitPx = Math.sqrt(Math.abs(m[0] * m[3] - m[1] * m[2]));
    const tol = TOL / unitPx;
    const emit = (list) => {
        const first = rings.length;
        for (const p of [].concat(list || [])) {
            for (const sub of flattenPath(p, tol)) {
                let q = sub.pts.map(([x, y]) => apply(m, x, y));
                q = simplify(q, 0.02);
                if (q.length < 2) continue;
                rings.push([pts.length / 2, q.length, sub.closed ? 1 : 0]);
                for (const [x, y] of q) pts.push(Math.round(x * UNIT), Math.round(y * UNIT));
                totalPts += q.length;
            }
        }
        return [first, rings.length - first];
    };
    const fill = emit(s.path);
    const accent = emit(s.accent);
    // tar1090 strokes at 2 * outlineWidth * strokeScale user units with paint-order
    // stroke, so outlineWidth * strokeScale user units show outside the fill.
    const strokePx = (s.strokeScale || 1) * unitPx;
    const accentPx = 0.6 * (s.accentMult || 1) * (s.strokeScale || 1) * unitPx;
    table.push({ name, w: s.w, h: s.h, noRotate: !!s.noRotate, strokePx, accentPx, fill, accent });
}

const idOf = (shape) => {
    const k = names.indexOf(shape);
    if (k < 0) throw new Error('unknown shape ' + shape);
    return k;
};
const mapTable = (obj) => Object.entries(obj).map(([key, v]) => [key, idOf(v[0]), v[1]]).sort((a, b) => (a[0] < b[0] ? -1 : a[0] > b[0] ? 1 : 0));

const lines = [];
lines.push('/* Generated by wasm/pack-icons.js from html/markers.js. Do not edit. */');
lines.push('#define ICON_UNIT ' + UNIT);
lines.push(`#define ICON_COUNT ${table.length}`);
lines.push('enum {');
table.forEach((t, k) => lines.push(`    ICON_${t.name.toUpperCase().replace(/[^A-Z0-9]/g, '_')} = ${k},`));
lines.push('};');
const chunk = (arr, n) => { const out = []; for (let k = 0; k < arr.length; k += n) out.push('    ' + arr.slice(k, k + n).join(',') + ','); return out; };
lines.push(`static const s16 icon_pts[${pts.length}] = {`, ...chunk(pts, 24), '};');
lines.push(`static const u32 icon_rings[${rings.length * 3}] = {`, ...chunk(rings.flat(), 24), '};');
lines.push('typedef struct { float w, h, stroke_px, accent_px; u16 fill0, nfill, accent0, naccent; u8 no_rotate; } icon_shape_t;');
lines.push(`static const icon_shape_t icon_shapes[ICON_COUNT] = {`);
for (const t of table) {
    lines.push(`    { ${+t.w.toFixed(3)}, ${+t.h.toFixed(3)}, ${t.strokePx.toFixed(4)}, ${t.accentPx.toFixed(4)}, ${t.fill[0]}, ${t.fill[1]}, ${t.accent[0]}, ${t.accent[1]}, ${t.noRotate ? 1 : 0} }, /* ${t.name} */`);
}
lines.push('};');
lines.push('typedef struct { char key[8]; u8 shape; float scale; } icon_map_t;');
for (const [cname, obj] of [['icon_designators', TypeDesignatorIcons], ['icon_descriptions', TypeDescriptionIcons], ['icon_categories', CategoryIcons]]) {
    const rows = mapTable(obj);
    lines.push(`#define ${cname.toUpperCase()}_COUNT ${rows.length}`);
    lines.push(`static const icon_map_t ${cname}[${rows.length}] = {`);
    for (const [key, id, scale] of rows) lines.push(`    { ${JSON.stringify(key)}, ${id}, ${scale} },`);
    lines.push('};');
}
fs.writeFileSync(outPath, lines.join('\n') + '\n');
console.log(`${outPath}: ${table.length} shapes, ${rings.length} rings, ${totalPts} points`);
