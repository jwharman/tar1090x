/* Map overlays drawn into the base layer: the receiver's coverage outline
 * (readsb's data/outline.json), class B, C and D airspace and runways
 * (html/aero.bin, packed by wasm/pack-aero.js from FAA and OurAirports data). */

enum { ML_OUTLINE = 1, ML_AIRSPACE = 2, ML_RUNWAYS = 4, ML_ALL = 7 };
static u32 map_layers = ML_ALL;   /* Options > Map */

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
    acc_fill(&ACC, BASE, RGB(230, 130, 40), 0.07f);
    acc_stroke(&ACC, pts, ol_n, 1, 1.6f * V.dpr, 0);
    acc_fill(&ACC, BASE, RGB(215, 110, 25), 0.85f);
}

/* ---- airspace and runways -------------------------------------------------- */
typedef struct { u8 cls; char name[44]; s16 lo, hi; float bx0, by0, bx1, by1; u32 r0; u16 nr; } aspace_t;
typedef struct { float x1, y1, x2, y2; u16 wft, lft; u8 flags; char e1[5], e2[5]; } rwy_t;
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
    if (len < 12 || b[0] != 'A' || b[1] != 'E' || b[2] != 'R' || b[3] != '1') return 0;
    u32 na = rd_u32(b + 4), nr = rd_u32(b + 8), o = 12;
    /* first pass: count rings and points */
    u32 rings = 0, pts = 0, q = o;
    for (u32 i = 0; i < na; i++) {
        if (q + 2 > len) return 0;
        q += 2 + b[q + 1];
        if (q + 6 > len) return 0;
        u16 rc = rd_u16(b + q + 4); q += 6;
        for (u32 r = 0; r < rc; r++) { if (q + 2 > len) return 0; u16 pc = rd_u16(b + q); q += 2 + pc * 8u; rings++; pts += pc; }
    }
    if (q + nr * 29u > len) return 0;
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
    for (u32 i = 0; i < nr; i++, o += 29) {
        rwy_t *w = &rwys[i];
        w->y1 = (float)merc_y((s32)rd_u32(b + o) / 1e5); w->x1 = (float)merc_x((s32)rd_u32(b + o + 4) / 1e5);
        w->y2 = (float)merc_y((s32)rd_u32(b + o + 8) / 1e5); w->x2 = (float)merc_x((s32)rd_u32(b + o + 12) / 1e5);
        w->wft = rd_u16(b + o + 16); w->lft = rd_u16(b + o + 18); w->flags = b[o + 20];
        for (int k = 0; k < 4; k++) { w->e1[k] = (char)b[o + 21 + k]; w->e2[k] = (char)b[o + 25 + k]; }
        w->e1[4] = w->e2[4] = 0;
        trim_right(w->e1); trim_right(w->e2);
    }
    naspace = na; nrings_all = rings; nrwy = nr;
    return 1;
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
