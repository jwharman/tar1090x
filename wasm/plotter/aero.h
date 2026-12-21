/* Map overlays drawn into the base layer: the receiver's coverage outline
 * (readsb's data/outline.json) and its range by altitude band, class B, C and
 * D airspace, runways and airports (html/aero.bin, packed by wasm/pack-aero.js
 * from FAA and OurAirports data) and FAA obstacles (html/obstacles.bin). */

enum { ML_OUTLINE = 1, ML_AIRSPACE = 2, ML_RUNWAYS = 4, ML_BANDS = 8, ML_RELIEF = 16, ML_OBST = 32, ML_AGG = 64, ML_TFR = 128, ML_TAIS = 256, ML_TFMS = 512, ML_ALL = 1023 };
#define ML_DEFAULT (ML_OUTLINE | ML_AIRSPACE | ML_RUNWAYS | ML_RELIEF | ML_OBST | ML_AGG | ML_TFR | ML_TAIS | ML_TFMS)
#define ML_NEW_V3 (ML_RELIEF | ML_OBST | ML_AGG)   /* layers added after settings v=2: on for older saved settings */
static u32 map_layers = ML_DEFAULT;   /* Options > Map */

/* ---- coverage outline: the furthest position heard in each direction, last 24 h ---- */
static float *ol_xy;   /* mercator x, y */
static int ol_n, ol_state;   /* 0 not asked, 1 asked, 2 have it */
static double ol_ms;

static void outline_loaded(const char *buf, u32 len) {
    js_t j; char key[16]; int f1 = 1;
    js_init(&j, buf, len);
    int n = 0;
    float *xy = 0;
    if (!js_eat(&j, '{')) return;
    while (js_member(&j, &f1, key, sizeof(key))) {
        if (!seq(key, "actualRange") || !js_eat(&j, '{')) { js_skip(&j); continue; }
        int f2 = 1;
        while (js_member(&j, &f2, key, sizeof(key))) {
            if (!seq(key, "last24h") || !js_eat(&j, '{')) { js_skip(&j); continue; }
            int f3 = 1;
            while (js_member(&j, &f3, key, sizeof(key))) {
                if (!seq(key, "points") || !js_eat(&j, '[')) { js_skip(&j); continue; }
                xy = xmalloc(2 * 4096 * sizeof(float));
                int f4 = 1;
                while (js_elem(&j, &f4)) {
                    if (!js_eat(&j, '[')) { js_skip(&j); continue; }
                    int f5 = 1, k = 0; double v[3] = { 0, 0, 0 };
                    while (js_elem(&j, &f5)) { if (k < 3 && js_peek(&j) != 'n') v[k] = js_num(&j); else js_skip(&j); k++; }
                    if (k >= 2 && xy && n < 4096) { xy[2 * n] = (float)merc_x(v[1]); xy[2 * n + 1] = (float)merc_y(v[0]); n++; }
                }
            }
        }
    }
    if (n >= 3) { xfree(ol_xy); ol_xy = xy; ol_n = n; ol_state = 2; }
    else xfree(xy);
}

static void draw_outline(void) {
    if (!(map_layers & ML_OUTLINE) || ol_n < 3) return;
    static float pts[2 * 4096];
    for (int k = 0; k < ol_n; k++) {
        pts[2 * k] = (float)((ol_xy[2 * k] - V.vx0) * V.scale);
        pts[2 * k + 1] = (float)((ol_xy[2 * k + 1] - V.vy0) * V.scale);
    }
    acc_poly(&ACC, pts, ol_n);
    acc_fill(&ACC, BASE, RGB(230, 130, 40), 0.035f);
    acc_stroke(&ACC, pts, ol_n, 1, 1.6f * V.dpr, 0);
    acc_fill(&ACC, BASE, RGB(215, 110, 25), 0.4f);
}

/* ---- airspace and runways -------------------------------------------------- */
typedef struct { u8 cls; char name[44]; s16 lo, hi; float bx0, by0, bx1, by1; u32 r0; u16 nr; } aspace_t;
typedef struct { float x1, y1, x2, y2; double lat1, lon1, lat2, lon2; u16 wft, lft, ap; u8 flags; char e1[5], e2[5]; } rwy_t;
typedef struct { double lat, lon; s16 elev; char id[9], name[73]; u32 r0; u16 nr; } airport_t;
static airport_t *airports;
static u32 nairport, *ap_rwys;   /* ap_rwys: runway indexes grouped by airport (r0, nr) */
static aspace_t *aspaces;
static u32 naspace, *ring_off, nrings_all;
static u16 *ring_len;
static float *as_pts;
static rwy_t *rwys;
static u32 nrwy;
static int aero_state;   /* 0 not asked, 1 asked, 2 loaded, 3 failed */
static char aero_url[96] = "aero.bin";

static u16 rd_u16(const u8 *p) { return (u16)(p[0] | p[1] << 8); }

static int aero_load(const u8 *b, u32 len) {
    if (len < 12 || b[0] != 'A' || b[1] != 'E' || b[2] != 'R' || (b[3] != '1' && b[3] != '2')) return 0;
    int v2 = b[3] == '2';
    u32 na = rd_u32(b + 4), nr = rd_u32(b + 8), nap = v2 ? rd_u32(b + 12) : 0, o = v2 ? 16 : 12, rsz = v2 ? 31 : 29;
    /* first pass: count rings and points */
    u32 rings = 0, pts = 0, q = o;
    for (u32 i = 0; i < na; i++) {
        if (q + 2 > len) return 0;
        q += 2 + b[q + 1];
        if (q + 6 > len) return 0;
        u16 rc = rd_u16(b + q + 4); q += 6;
        for (u32 r = 0; r < rc; r++) { if (q + 2 > len) return 0; u16 pc = rd_u16(b + q); q += 2 + pc * 8u; rings++; pts += pc; }
    }
    if (q + nr * rsz > len) return 0;
    aspaces = xcalloc(na * sizeof(aspace_t)); ring_off = xmalloc((rings + 1) * 4); ring_len = xmalloc((rings + 1) * 2);
    as_pts = xmalloc((pts + 1) * 2 * sizeof(float)); rwys = xmalloc((nr + 1) * sizeof(rwy_t));
    if (!aspaces || !ring_off || !ring_len || !as_pts || !rwys) return 0;
    u32 ri = 0, pi = 0;
    for (u32 i = 0; i < na; i++) {
        aspace_t *a = &aspaces[i];
        a->cls = b[o];
        u32 nl = b[o + 1];
        for (u32 k = 0; k < nl && k + 1 < sizeof(a->name); k++) a->name[k] = (char)b[o + 2 + k];
        o += 2 + nl;
        a->lo = (s16)rd_u16(b + o); a->hi = (s16)rd_u16(b + o + 2);
        u16 rc = rd_u16(b + o + 4); o += 6;
        a->r0 = ri; a->nr = rc;
        a->bx0 = a->by0 = 1e9f; a->bx1 = a->by1 = -1e9f;
        for (u32 r = 0; r < rc; r++) {
            u16 pc = rd_u16(b + o); o += 2;
            ring_off[ri] = pi; ring_len[ri] = pc; ri++;
            for (u32 k = 0; k < pc; k++, o += 8, pi++) {
                double lon = (s32)rd_u32(b + o) / 1e5, lat = (s32)rd_u32(b + o + 4) / 1e5;
                float x = (float)merc_x(lon), y = (float)merc_y(lat);
                as_pts[2 * pi] = x; as_pts[2 * pi + 1] = y;
                a->bx0 = fminf_(a->bx0, x); a->by0 = fminf_(a->by0, y);
                a->bx1 = MAX(a->bx1, x); a->by1 = MAX(a->by1, y);
            }
        }
    }
    for (u32 i = 0; i < nr; i++, o += rsz) {
        rwy_t *w = &rwys[i];
        w->lat1 = (s32)rd_u32(b + o) / 1e5; w->lon1 = (s32)rd_u32(b + o + 4) / 1e5;
        w->lat2 = (s32)rd_u32(b + o + 8) / 1e5; w->lon2 = (s32)rd_u32(b + o + 12) / 1e5;
        w->y1 = (float)merc_y(w->lat1); w->x1 = (float)merc_x(w->lon1);
        w->y2 = (float)merc_y(w->lat2); w->x2 = (float)merc_x(w->lon2);
        w->ap = v2 ? rd_u16(b + o + 29) : 0xffff;
        w->wft = rd_u16(b + o + 16); w->lft = rd_u16(b + o + 18); w->flags = b[o + 20];
        for (int k = 0; k < 4; k++) { w->e1[k] = (char)b[o + 21 + k]; w->e2[k] = (char)b[o + 25 + k]; }
        w->e1[4] = w->e2[4] = 0;
        trim_right(w->e1); trim_right(w->e2);
    }
    naspace = na; nrings_all = rings; nrwy = nr;
    if (nap) {   /* airports, and their runways grouped */
        airports = xcalloc(nap * sizeof(airport_t)); ap_rwys = xmalloc((nr + 1) * 4);
        if (!airports || !ap_rwys) return 1;
        for (u32 i = 0; i < nap; i++) {
            airport_t *a = &airports[i];
            if (o + 12 > len) return 1;
            a->lat = (s32)rd_u32(b + o) / 1e5; a->lon = (s32)rd_u32(b + o + 4) / 1e5; a->elev = (s16)rd_u16(b + o + 8);
            u32 n = b[o + 10]; o += 11;
            for (u32 k = 0; k < n && k < 8 && o + k < len; k++) a->id[k] = (char)b[o + k];
            o += n;
            if (o >= len) return 1;
            n = b[o]; o++;
            for (u32 k = 0; k < n && k + 1 < sizeof(a->name) && o + k < len; k++) a->name[k] = (char)b[o + k];
            o += n;
        }
        for (u32 i = 0; i < nr; i++) if (rwys[i].ap < nap) airports[rwys[i].ap].nr++;
        u32 at = 0;
        for (u32 i = 0; i < nap; i++) { airports[i].r0 = at; at += airports[i].nr; airports[i].nr = 0; }
        for (u32 i = 0; i < nr; i++) if (rwys[i].ap < nap) { airport_t *a = &airports[rwys[i].ap]; ap_rwys[a->r0 + a->nr++] = i; }
        nairport = nap;
    }
    return 1;
}

/* ---- obstacles (FAA Digital Obstacle File, 200 ft and taller) ------------------ */
typedef struct { float x, y; u16 agl, amsl; u8 flags; } obst_t;
typedef struct { float x0, y0, x1, y1; u32 i0, n; } ocell_t;
static obst_t *obsts;
static ocell_t *ocells;
static u32 nocell, nobst;
static int obst_state;   /* 0 not asked, 1 asked, 2 loaded, 3 failed */
static char obst_url[96] = "obstacles.bin";

static int obst_load(const u8 *b, u32 len) {
    if (len < 8 || b[0] != 'O' || b[1] != 'B' || b[2] != 'S' || b[3] != '1') return 0;
    u32 nc = rd_u32(b + 4), o = 8, total = 0;
    for (u32 c = 0, q = 8; c < nc; c++) { if (q + 8 > len) return 0; u32 n = rd_u32(b + q + 4); total += n; q += 8 + n * 9; if (q > len) return 0; }
    obsts = xmalloc((total + 1) * sizeof(obst_t)); ocells = xmalloc((nc + 1) * sizeof(ocell_t));
    if (!obsts || !ocells) return 0;
    u32 at = 0;
    for (u32 c = 0; c < nc; c++) {
        double s0 = (s16)rd_u16(b + o), w0 = (s16)rd_u16(b + o + 2);
        u32 n = rd_u32(b + o + 4); o += 8;
        ocell_t *cl = &ocells[c];
        cl->x0 = (float)merc_x(w0); cl->x1 = (float)merc_x(w0 + 1); cl->y0 = (float)merc_y(s0 + 1); cl->y1 = (float)merc_y(s0);
        cl->i0 = at; cl->n = n;
        for (u32 k = 0; k < n; k++, o += 9, at++) {
            obst_t *t = &obsts[at];
            t->x = (float)merc_x(w0 + rd_u16(b + o) / 65536.0); t->y = (float)merc_y(s0 + rd_u16(b + o + 2) / 65536.0);
            t->agl = rd_u16(b + o + 4); t->amsl = rd_u16(b + o + 6); t->flags = b[o + 8];
        }
    }
    nocell = nc; nobst = total;
    return 1;
}

/* the smallest obstacle drawn at this zoom */
static int obst_min_agl(void) { return V.z >= 10 ? 200 : V.z >= 9 ? 300 : V.z >= 8 ? 500 : 1000; }

static void draw_obstacles(void) {
    if (!(map_layers & ML_OBST) || V.z < 7) return;
    if (obst_state == 0) { obst_state = 1; request(F_OBST, 0, obst_url, 0); }
    if (obst_state != 2) return;
    float u = V.dpr;
    double vx1 = V.vx0 + V.W / V.scale, vy1 = V.vy0 + V.H / V.scale;
    int min_agl = obst_min_agl(), f = font_pick(1, 10 * u), fs = font_pick(0, 9.5f * u), lab = reg_labels && V.z >= 11;
    u32 ink = RGB(25, 45, 120), red = RGB(220, 40, 40);
    /* one symbol per 9-pixel square, the tallest first: wind farms would otherwise bury the map */
    enum { OG = 9 };
    int gw = (int)(V.W / (OG * u)) + 3, gh = (int)(V.H / (OG * u)) + 3;
    static u8 occ[(4096 / OG + 3) * (2560 / OG + 3)];
    int use_grid = V.z < 12.5f && gw * gh <= (int)sizeof(occ);
    if (use_grid) zero_bytes(occ, (u32)(gw * gh));
    int turbines = V.z >= 10.5f;
    /* labels: one per 46 x 24 pixel box, so they never pile up */
    enum { LGW = 46, LGH = 24 };
    int lw = (int)(V.W / (LGW * u)) + 3, lh = (int)(V.H / (LGH * u)) + 3;
    static u8 locc[(4096 / LGW + 3) * (2560 / LGH + 3)];
    if (lab && lw * lh <= (int)sizeof(locc)) zero_bytes(locc, (u32)(lw * lh)); else lab = 0;   /* wind turbines only close in: hundreds of them sit in each farm */
    for (int pass = 0; pass < 2; pass++)
    for (u32 c = 0; c < nocell; c++) {
        ocell_t *cl = &ocells[c];
        if (cl->x1 < V.vx0 || cl->x0 > vx1 || cl->y1 < V.vy0 || cl->y0 > vy1) continue;
        for (u32 k = cl->i0; k < cl->i0 + cl->n; k++) {
            obst_t *t = &obsts[k];
            if (t->agl < min_agl || (pass == 0) != (t->agl >= 1000)) continue;   /* the tall ones claim their squares first */
            if ((t->flags & 7) == 2 && !turbines) continue;
            float x = (float)((t->x - V.vx0) * V.scale), y = (float)((t->y - V.vy0) * V.scale);
            if (x < -10 || y < -10 || x > V.W + 10 || y > V.H + 10) continue;
            if (use_grid) {
                int gx = (int)((x + 10) / (OG * u)), gy = (int)((y + 10) / (OG * u));
                if (gx < 0 || gy < 0 || gx >= gw || gy >= gh || occ[gy * gw + gx]) continue;
                occ[gy * gw + gx] = 1;
            }
            float h = (t->agl >= 1000 ? 11 : 8) * u, w = h * 0.45f;
            float leg[6] = { x - w, y, x, y - h, x + w, y };   /* the chart symbol: an inverted V */
            acc_stroke(&ACC, leg, 3, 0, (t->agl >= 1000 ? 1.6f : 1.2f) * u, 0);
            acc_disc(&ACC, x, y - 0.5f * u, 1.3f * u, 8);
            acc_fill(&ACC, BASE, ink, 0.9f);
            if ((t->flags & 7) == 2) { acc_disc(&ACC, x, y - h, 1.8f * u, 8); acc_fill(&ACC, BASE, ink, 0.9f); }
            if (t->flags & 8) { acc_disc(&ACC, x, y - h - 2.2f * u, 1.5f * u, 8); acc_fill(&ACC, BASE, red, 0.95f); }
            int free_ = 0;
            if (lab && ((t->flags & 7) != 2 || V.z >= 13)) {
                int gx = (int)((x + w + 2 * u + 10) / (LGW * u)), gy = (int)((y + 10) / (LGH * u));
                if (gx >= 0 && gy >= 0 && gx + 1 < lw && gy < lh && !locc[gy * lw + gx] && !locc[gy * lw + gx + 1]) { locc[gy * lw + gx] = locc[gy * lw + gx + 1] = 1; free_ = 1; }
            }
            if (free_) {   /* height above sea level, and above the ground in brackets */
                char tx[24], ta[16]; sb_t b; sb_init(&b, tx, sizeof(tx)); sb_thou(&b, t->amsl);
                sb_init(&b, ta, sizeof(ta)); sb_c(&b, '('); sb_thou(&b, t->agl); sb_c(&b, ')');
                draw_text_halo(BASE, V.W, V.H, f, x + w + 2 * u, y - h * 0.4f, tx, ink, RGB(255, 255, 255), 1.3f * u);
                draw_text_halo(BASE, V.W, V.H, fs, x + w + 2 * u, y - h * 0.4f + fonts[f].ascent + u, ta, ink, RGB(255, 255, 255), 1.3f * u);
            }
        }
    }
}

/* ---- range by altitude band ------------------------------------------------------- */
/* The furthest position in each 2-degree direction for aircraft below 10,000 ft,
 * from 10,000 to 25,000 ft and above: from the server's extras/range.json
 * (seven days, tar1090x-extras) when it is there, else from the positions this
 * page holds (replay.h). */
#define BAND_BINS 180
static float band_lat[3][BAND_BINS], band_lon[3][BAND_BINS], band_nm[3][BAND_BINS];
static int band_server, band_state;   /* band_state: 0 not asked, 1 asked, 2 have it, 3 none on the server */
static double band_ms, band_days;
static const u32 band_col[3] = { RGB(215, 135, 45), RGB(50, 165, 85), RGB(70, 115, 230) };
static const char *band_name[3] = { "below 10,000 ft", "10,000 to 25,000 ft", "above 25,000 ft" };

static void bands_loaded(const char *buf, u32 len) {
    js_t j; char key[16]; int f1 = 1, bi = 0, any = 0;
    js_init(&j, buf, len);
    if (!js_eat(&j, '{')) return;
    float lat[3][BAND_BINS], lon[3][BAND_BINS];
    zero_bytes(lat, sizeof(lat)); zero_bytes(lon, sizeof(lon));
    double days = 0;
    while (js_member(&j, &f1, key, sizeof(key))) {
        if (seq(key, "days") && js_peek(&j) != 'n') { days = js_num(&j); continue; }
        if (!seq(key, "bands") || !js_eat(&j, '[')) { js_skip(&j); continue; }
        int f2 = 1;
        while (js_elem(&j, &f2)) {   /* each band: {"points": [[lat, lon] or null, ...]} */
            if (bi >= 3 || !js_eat(&j, '{')) { js_skip(&j); continue; }
            int f3 = 1;
            while (js_member(&j, &f3, key, sizeof(key))) {
                if (!seq(key, "points") || !js_eat(&j, '[')) { js_skip(&j); continue; }
                int f4 = 1, k = 0;
                while (js_elem(&j, &f4)) {
                    if (k < BAND_BINS && js_peek(&j) == '[') {
                        js_eat(&j, '[');
                        int f5 = 1, m = 0; double v[2] = { 0, 0 };
                        while (js_elem(&j, &f5)) { if (m < 2 && js_peek(&j) != 'n') v[m] = js_num(&j); else js_skip(&j); m++; }
                        lat[bi][k] = (float)v[0]; lon[bi][k] = (float)v[1]; any = 1;
                    } else js_skip(&j);
                    k++;
                }
            }
            bi++;
        }
    }
    if (!any || !have_rx) return;
    for (int b = 0; b < 3; b++)
        for (int k = 0; k < BAND_BINS; k++) {
            band_lat[b][k] = lat[b][k]; band_lon[b][k] = lon[b][k];
            band_nm[b][k] = lat[b][k] || lon[b][k] ? (float)gc_dist_nm(rx_lat, rx_lon, lat[b][k], lon[b][k]) : 0;
        }
    band_server = 1; band_days = days;
}

static int band_of(float alt) { return alt < 10000 ? 0 : alt < 25000 ? 1 : 2; }

static void draw_bands(void) {
    if (!(map_layers & ML_BANDS) || !have_rx) return;
    static float pts[2 * BAND_BINS];
    for (int b = 0; b < 3; b++) {
        int n = 0;
        for (int k = 0; k < BAND_BINS; k++) {
            if (band_nm[b][k] < 1) continue;
            pts[2 * n] = (float)((merc_x(band_lon[b][k]) - V.vx0) * V.scale);
            pts[2 * n + 1] = (float)((merc_y(band_lat[b][k]) - V.vy0) * V.scale);
            n++;
        }
        if (n < 3) continue;
        acc_stroke(&ACC, pts, n, 1, 1.4f * V.dpr, 0);
        acc_fill(&ACC, BASE, band_col[b], 0.6f);
    }
}

static void level_text(sb_t *b, int v) { if (v < 0) sb_s(b, "SFC"); else sb_i(b, v); }

static void draw_aero(void) {
    int want = (map_layers & ML_AIRSPACE && V.z >= 7) || (map_layers & ML_RUNWAYS && V.z >= 10);
    if (aero_state == 0 && want) { aero_state = 1; request(F_AERO, 0, aero_url, 0); }
    if (aero_state != 2 || !want) return;
    float u = V.dpr;
    double vx1 = V.vx0 + V.W / V.scale, vy1 = V.vy0 + V.H / V.scale;
    static float pts[2 * 8192];
    if ((map_layers & ML_AIRSPACE) && V.z >= 7) {
        static const u32 col[3] = { RGB(30, 80, 210), RGB(185, 30, 140), RGB(30, 80, 210) };
        int f = font_pick(1, 10.5f * u);
        for (u32 i = 0; i < naspace; i++) {
            aspace_t *a = &aspaces[i];
            if (a->bx1 < V.vx0 || a->bx0 > vx1 || a->by1 < V.vy0 || a->by0 > vy1 || a->cls > 2) continue;
            float lx = 0, ly = 1e9f, bw = (float)((a->bx1 - a->bx0) * V.scale);
            for (u32 r = a->r0; r < a->r0 + a->nr; r++) {
                int n = MIN(ring_len[r], 8192);
                const float *s = as_pts + 2 * ring_off[r];
                for (int k = 0; k < n; k++) {
                    pts[2 * k] = (float)((s[2 * k] - V.vx0) * V.scale); pts[2 * k + 1] = (float)((s[2 * k + 1] - V.vy0) * V.scale);
                    if (pts[2 * k + 1] < ly) { ly = pts[2 * k + 1]; lx = pts[2 * k]; }
                }
                if (a->cls == 2) acc_dashed(&ACC, pts, n, 1.3f * u, 7 * u, 4 * u);
                else acc_stroke(&ACC, pts, n, 1, (a->cls == 0 ? 1.7f : 1.4f) * u, 0);
            }
            acc_fill(&ACC, BASE, col[a->cls], 0.8f);
            if (reg_labels && V.z >= 8.5 && bw > 70 * u) {   /* "B 100/SFC" at the top of the shelf */
                char t[24]; sb_t b; sb_init(&b, t, sizeof(t));
                sb_c(&b, (char)('B' + a->cls)); sb_c(&b, ' '); level_text(&b, a->hi); sb_c(&b, '/'); level_text(&b, a->lo);
                float tw = text_width(f, t);
                draw_text_halo(BASE, V.W, V.H, f, lx - tw / 2, ly + fonts[f].ascent + 3 * u, t, col[a->cls], RGB(255, 255, 255), 1.3f * u);
            }
        }
    }
    if ((map_layers & ML_RUNWAYS) && V.z >= 10) {
        double lat = merc_lat(V.cy), mpx = 40075016.686 * cos_(lat * PI / 180) / V.scale;   /* metres per pixel */
        int f = font_pick(1, 11 * u);
        for (int pass = 0; pass < 2; pass++) {
            int any = 0;
            for (u32 i = 0; i < nrwy; i++) {
                rwy_t *w = &rwys[i];
                if ((w->flags & 1) != pass) continue;
                float x1 = (float)((w->x1 - V.vx0) * V.scale), y1 = (float)((w->y1 - V.vy0) * V.scale);
                float x2 = (float)((w->x2 - V.vx0) * V.scale), y2 = (float)((w->y2 - V.vy0) * V.scale);
                if ((x1 < -20 && x2 < -20) || (y1 < -20 && y2 < -20) || (x1 > V.W + 20 && x2 > V.W + 20) || (y1 > V.H + 20 && y2 > V.H + 20)) continue;
                float hw = (float)MAX(1.0 * u, w->wft * 0.3048 / mpx / 2);
                acc_segment(&ACC, x1, y1, x2, y2, hw);
                any = 1;
            }
            if (any) acc_fill(&ACC, BASE, pass ? RGB(70, 74, 88) : RGB(165, 150, 115), 1);
        }
        if (reg_labels && V.z >= 12.5)
            for (u32 i = 0; i < nrwy; i++) {
                rwy_t *w = &rwys[i];
                float x1 = (float)((w->x1 - V.vx0) * V.scale), y1 = (float)((w->y1 - V.vy0) * V.scale);
                float x2 = (float)((w->x2 - V.vx0) * V.scale), y2 = (float)((w->y2 - V.vy0) * V.scale);
                if ((x1 < 0 && x2 < 0) || (y1 < 0 && y2 < 0) || (x1 > V.W && x2 > V.W) || (y1 > V.H && y2 > V.H)) continue;
                float dx = x1 - x2, dy = y1 - y2, l = (float)sqrt_(dx * dx + dy * dy);
                if (l < 40 * u) continue;
                dx /= l; dy /= l;
                const char *e[2] = { w->e1, w->e2 };
                float ex[2] = { x1 + dx * 12 * u, x2 - dx * 12 * u }, ey[2] = { y1 + dy * 12 * u, y2 - dy * 12 * u };
                for (int k = 0; k < 2; k++) {
                    if (!e[k][0]) continue;
                    float tw = text_width(f, e[k]);
                    draw_text_halo(BASE, V.W, V.H, f, ex[k] - tw / 2, ey[k] + fonts[f].ascent / 2.0f, e[k], RGB(40, 40, 50), RGB(255, 255, 255), 1.4f * u);
                }
            }
    }
}
