/* Base map: decodes html/basemap.bin (see wasm/pack-basemap.js) and draws it. */

#define WORLD_FIX 16777216.0   /* basemap coordinates are mercator * 2^24 */

typedef struct { s32 x0, y0, x1, y1; u32 ring0, nring; u8 minz; } feat_t;
typedef struct { u32 pt0, n; } ring_t;
typedef struct { s32 x, y; u8 rank, minz; char name[41]; } place_t;
typedef struct {
    u8 kind, loaded;
    feat_t *f; u32 nf;
    ring_t *r; u32 nr;
    s32 *pts; u32 npts;
    place_t *pl; u32 npl;
} layer_t;

enum { L_LAND110 = 1, L_LAND50, L_LAKES, L_BORDERS, L_STATES, L_ARTCC, L_CITIES, L_AIRPORTS, L_COUNT };
static layer_t layers[L_COUNT];
static int map_ready;

static u32 rd_varint(const u8 **p, const u8 *e) {
    u32 v = 0; int sh = 0;
    while (*p < e) {
        u8 b = *(*p)++;
        v |= (u32)(b & 0x7f) << sh;
        if (!(b & 0x80)) break;
        sh += 7;
    }
    return v;
}
static s32 rd_zz(const u8 **p, const u8 *e) { u32 v = rd_varint(p, e); return (s32)(v >> 1) ^ -(s32)(v & 1); }
static u32 rd_u32(const u8 *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((u32)p[3] << 24); }

static int decode_shapes(layer_t *L, const u8 *p, const u8 *e) {
    const u8 *start = p;
    u32 nf = rd_varint(&p, e), nr = 0, np = 0;
    for (u32 i = 0; i < nf && p < e; i++) {
        p++;
        u32 rings = rd_varint(&p, e);
        nr += rings;
        for (u32 r = 0; r < rings; r++) {
            u32 n = rd_varint(&p, e);
            np += n;
            for (u32 k = 0; k < 2 * n; k++) rd_varint(&p, e);
        }
    }
    L->f = xmalloc(nf * sizeof(feat_t));
    L->r = xmalloc(nr * sizeof(ring_t));
    L->pts = xmalloc(np * 2 * sizeof(s32));
    if (!L->f || !L->r || !L->pts) return 0;
    p = start;
    rd_varint(&p, e);
    u32 ri = 0, pi = 0;
    for (u32 i = 0; i < nf; i++) {
        feat_t *f = &L->f[i];
        f->minz = *p++;
        f->nring = rd_varint(&p, e);
        f->ring0 = ri;
        f->x0 = f->y0 = 0x7fffffff; f->x1 = f->y1 = -0x7fffffff;
        for (u32 r = 0; r < f->nring; r++) {
            u32 n = rd_varint(&p, e);
            L->r[ri].pt0 = pi; L->r[ri].n = n; ri++;
            s32 x = 0, y = 0;
            for (u32 k = 0; k < n; k++) {
                x += rd_zz(&p, e); y += rd_zz(&p, e);
                L->pts[2 * pi] = x; L->pts[2 * pi + 1] = y; pi++;
                if (x < f->x0) f->x0 = x;
                if (x > f->x1) f->x1 = x;
                if (y < f->y0) f->y0 = y;
                if (y > f->y1) f->y1 = y;
            }
        }
    }
    L->nf = nf; L->nr = nr; L->npts = np;
    return 1;
}

static int decode_points(layer_t *L, const u8 *p, const u8 *e) {
    u32 n = rd_varint(&p, e);
    L->pl = xmalloc(n * sizeof(place_t));
    if (!L->pl) return 0;
    u32 k = 0;
    for (; k < n && p < e; k++) {
        place_t *q = &L->pl[k];
        q->x = (s32)rd_varint(&p, e);
        q->y = (s32)rd_varint(&p, e);
        q->rank = *p++;
        q->minz = *p++;
        u32 len = *p++;
        u32 c = MIN(len, 40u);
        for (u32 i = 0; i < c; i++) q->name[i] = (char)p[i];
        q->name[c] = 0;
        p += len;
    }
    L->npl = k;
    return 1;
}

static int map_load(const u8 *buf, u32 n) {
    if (n < 12 || buf[0] != 'B' || buf[1] != 'M' || buf[2] != 'A' || buf[3] != 'P' || rd_u32(buf + 4) != 1) return 0;
    u32 count = rd_u32(buf + 8);
    const u8 *p = buf + 12, *e = buf + n;
    for (u32 i = 0; i < count && p + 6 <= e; i++) {
        u8 id = p[0], kind = p[1];
        u32 len = rd_u32(p + 2);
        p += 6;
        if (p + len > e) return 0;
        if (id < L_COUNT) {
            layer_t *L = &layers[id];
            L->kind = kind;
            L->loaded = kind == 3 ? decode_points(L, p, p + len) : decode_shapes(L, p, p + len);
        }
        p += len;
    }
    map_ready = 1;
    return 1;
}

/* ---- drawing ------------------------------------------------------------ */

static float *scr;          /* screen-space scratch for one ring */
static u32 scr_cap;

static int scr_reserve(u32 n) {
    if (n <= scr_cap) return 1;
    xfree(scr);
    scr_cap = n + 1024;
    scr = xmalloc(scr_cap * 2 * sizeof(float));
    return scr != 0;
}

/* world fixed -> screen, dropping points closer than `tol` px to the last kept one */
static int ring_screen(const layer_t *L, const ring_t *r, float tol) {
    if (!scr_reserve(r->n)) return 0;
    double k = V.scale / WORLD_FIX, ox = V.vx0 * V.scale, oy = V.vy0 * V.scale;
    const s32 *p = L->pts + 2 * r->pt0;
    int m = 0;
    float lx = 0, ly = 0;
    for (u32 i = 0; i < r->n; i++) {
        float x = (float)(p[2 * i] * k - ox), y = (float)(p[2 * i + 1] * k - oy);
        if (m && i + 1 < r->n) {
            float dx = x - lx, dy = y - ly;
            if (dx < tol && dx > -tol && dy < tol && dy > -tol) continue;
        }
        scr[2 * m] = x; scr[2 * m + 1] = y; m++;
        lx = x; ly = y;
    }
    return m;
}

static int feat_visible(const feat_t *f, float margin) {
    double k = V.scale / WORLD_FIX;
    double x0 = f->x0 * k - V.vx0 * V.scale, x1 = f->x1 * k - V.vx0 * V.scale;
    double y0 = f->y0 * k - V.vy0 * V.scale, y1 = f->y1 * k - V.vy0 * V.scale;
    return x1 >= -margin && x0 <= V.W + margin && y1 >= -margin && y0 <= V.H + margin;
}

static void draw_area_layer(int id, u32 color) {
    layer_t *L = &layers[id];
    if (!L->loaded) return;
    for (u32 i = 0; i < L->nf; i++) {
        feat_t *f = &L->f[i];
        if (f->minz > (V.z + 1.5) * 10 || !feat_visible(f, 2)) continue;
        for (u32 r = 0; r < f->nring; r++) {
            int m = ring_screen(L, &L->r[f->ring0 + r], 0.6f);
            if (m >= 3) acc_poly(&ACC, scr, m);
        }
    }
    acc_fill(&ACC, BASE, color, 1);
}

/* polyline with an on/off dash pattern measured along the line */
static void acc_dashed(acc_t *t, const float *xy, int n, float width, float on, float off) {
    float phase = 0, hw = width / 2;
    int drawing = 1;
    for (int i = 0; i + 1 < n; i++) {
        float ax = xy[2 * i], ay = xy[2 * i + 1], bx = xy[2 * i + 2], by = xy[2 * i + 3];
        float dx = bx - ax, dy = by - ay, len = (float)sqrt_(dx * dx + dy * dy), pos = 0;
        if (len < 1e-3f) continue;
        while (pos < len) {
            float left = (drawing ? on : off) - phase;
            float step = MIN(left, len - pos);
            if (drawing) acc_segment(t, ax + dx * pos / len, ay + dy * pos / len, ax + dx * (pos + step) / len, ay + dy * (pos + step) / len, hw);
            pos += step; phase += step;
            if (phase >= (drawing ? on : off) - 1e-4f) { phase = 0; drawing = !drawing; }
        }
    }
}

static void draw_line_layer(int id, u32 color, float width, float alpha, float dash) {
    layer_t *L = &layers[id];
    if (!L->loaded) return;
    for (u32 i = 0; i < L->nf; i++) {
        feat_t *f = &L->f[i];
        if (f->minz > (V.z + 0.5) * 10 || !feat_visible(f, width)) continue;
        for (u32 r = 0; r < f->nring; r++) {
            int m = ring_screen(L, &L->r[f->ring0 + r], 0.7f);
            if (m < 2) continue;
            if (dash > 0) acc_dashed(&ACC, scr, m, width, dash, dash * 0.7f);
            else acc_stroke(&ACC, scr, m, 0, width, 0);
        }
    }
    acc_fill(&ACC, BASE, color, alpha);
}

/* ---- labels with greedy collision avoidance ------------------------------ */
typedef struct { float x0, y0, x1, y1; } box_t;
#define MAX_BOXES 2048
static box_t boxes[MAX_BOXES];
static int nboxes;

static int box_free(float x0, float y0, float x1, float y1) {
    if (x0 < 0 || y0 < 0 || x1 > V.W || y1 > V.H) return 0;
    for (int i = 0; i < nboxes; i++)
        if (x0 < boxes[i].x1 && x1 > boxes[i].x0 && y0 < boxes[i].y1 && y1 > boxes[i].y0) return 0;
    return 1;
}
static void box_add(float x0, float y0, float x1, float y1) {
    if (nboxes < MAX_BOXES) { boxes[nboxes].x0 = x0; boxes[nboxes].y0 = y0; boxes[nboxes].x1 = x1; boxes[nboxes].y1 = y1; nboxes++; }
}

static void draw_places(int id, int font, u32 dot, u32 text, int airport, float zbias, int limit) {
    layer_t *L = &layers[id];
    if (!L->loaded) return;
    double k = V.scale / WORLD_FIX;
    float u = V.dpr, asc = fonts[font].ascent, desc = fonts[font].descent;
    int shown = 0;
    for (u32 i = 0; i < L->npl && shown < limit; i++) {
        place_t *q = &L->pl[i];
        if (q->minz > (V.z + zbias) * 10) continue;
        float x = (float)(q->x * k - V.vx0 * V.scale), y = (float)(q->y * k - V.vy0 * V.scale);
        if (x < -50 || y < -20 || x > V.W + 50 || y > V.H + 20) continue;
        float tw = text_width(font, q->name), r = (airport ? 3.2f : 2.6f) * u, pad = 2 * u;
        /* try right, then left of the symbol */
        float lx = x + r + 3 * u, ly = y + (asc - desc) / 2 - 1 * u;
        if (!box_free(x - r - pad, y - r - pad, lx + tw + pad, ly + desc + pad)) {
            lx = x - r - 3 * u - tw;
            if (!box_free(lx - pad, y - r - pad, x + r + pad, ly + desc + pad)) continue;
            box_add(lx - pad, y - r - pad, x + r + pad, ly + desc + pad);
        } else {
            box_add(x - r - pad, y - r - pad, lx + tw + pad, ly + desc + pad);
        }
        if (airport) {
            acc_disc(&ACC, x, y, r, 12);
            acc_fill(&ACC, BASE, dot, 1);
            acc_segment(&ACC, x - r * 0.75f, y + r * 0.35f, x + r * 0.75f, y - r * 0.35f, 0.6f * u);
            acc_fill(&ACC, BASE, RGB(255, 255, 255), 1);
        } else {
            acc_disc(&ACC, x, y, r, 12);
            acc_fill(&ACC, BASE, RGB(255, 255, 255), 1);
            acc_disc(&ACC, x, y, r * 0.62f, 12);
            acc_fill(&ACC, BASE, dot, 1);
        }
        draw_text_halo(BASE, V.W, V.H, font, lx, ly, q->name, text, RGB(255, 255, 255), 1.4f * u);
        shown++;
    }
}
