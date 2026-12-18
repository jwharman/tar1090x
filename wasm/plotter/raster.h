/* Anti-aliased software rasterizer.
 *
 * Every filled shape goes through one signed-area accumulation buffer (the
 * technique from font-rs): edges add signed coverage to cells, and a prefix sum
 * along each row turns that into pixel coverage. Polygons with consistently
 * oriented rings union cleanly, holes cancel, and thick lines are just quads.
 * Shapes accumulate until acc_fill() composites them in one colour and clears
 * the touched cells.
 */

#define RGB(r, g, b) ((u32)(r) | ((u32)(g) << 8) | ((u32)(b) << 16))

typedef struct {
    float *a;        /* (w + 2) x h cells */
    u32 *bits;       /* one bit per touched cell, bw words per row */
    int w, h, bw;
    int x0, y0, x1, y1;  /* dirty bounds, exclusive maximum */
    int cx0, cy0, cx1, cy1;  /* acc_fill only paints inside this rectangle */
} acc_t;

static void acc_clip(acc_t *t, int x0, int y0, int x1, int y1) { t->cx0 = x0; t->cy0 = y0; t->cx1 = x1; t->cy1 = y1; }
static void acc_noclip(acc_t *t) { acc_clip(t, 0, 0, 1 << 30, 1 << 30); }

/* mark cells a..c (inclusive) of a row as touched */
static inline void acc_mark(u32 *b, int a, int c) {
    for (int x = a; x <= c; x++) b[x >> 5] |= 1u << (x & 31);
}

static void acc_reset(acc_t *t) { t->x0 = t->w + 2; t->y0 = t->h; t->x1 = 0; t->y1 = 0; }

static inline void blend(u32 *p, u32 c, float a) {
    if (a >= 0.996f) { *p = c | 0xff000000u; return; }
    u32 d = *p, ia = (u32)(a * 256.0f), id = 256 - ia;
    u32 rb = (((c & 0xff00ffu) * ia + (d & 0xff00ffu) * id) >> 8) & 0xff00ffu;
    u32 g = (((c & 0x00ff00u) * ia + (d & 0x00ff00u) * id) >> 8) & 0x00ff00u;
    *p = 0xff000000u | rb | g;
}

/* one edge whose x lies in [0, w] */
static void acc_seg(acc_t *t, float ax, float ay, float bx, float by) {
    if (ay == by) return;
    float dir = 1;
    if (ay > by) { float tx = ax, ty = ay; ax = bx; ay = by; bx = tx; by = ty; dir = -1; }
    if (by <= 0 || ay >= t->h) return;
    float dxdy = (bx - ax) / (by - ay);
    float x = ax;
    if (ay < 0) { x -= ay * dxdy; ay = 0; }
    if (by > t->h) by = (float)t->h;
    if (ay >= by) return;
    int ys = (int)ay, ye = (int)ceil_(by);
    if (ye > t->h) ye = t->h;
    int stride = t->w + 2;
    int mx0 = (int)floor_(MIN(ax, bx)), mx1 = (int)ceil_(MAX(ax, bx)) + 2;
    if (mx0 < 0) mx0 = 0;
    if (mx1 > t->w + 2) mx1 = t->w + 2;
    if (mx0 < t->x0) t->x0 = mx0;
    if (mx1 > t->x1) t->x1 = mx1;
    if (ys < t->y0) t->y0 = ys;
    if (ye > t->y1) t->y1 = ye;
    for (int y = ys; y < ye; y++) {
        float *row = t->a + y * stride;
        u32 *bits = t->bits + y * t->bw;
        float dy = MIN((float)(y + 1), by) - MAX((float)y, ay);
        float xn = x + dxdy * dy;
        float d = dy * dir;
        float x0 = x < xn ? x : xn, x1 = x < xn ? xn : x;
        if (x0 < 0) x0 = 0;
        if (x1 > t->w) x1 = (float)t->w;
        float x0fl = (float)floor_(x0);
        int x0i = (int)x0fl;
        float x1ce = (float)ceil_(x1);
        int x1i = (int)x1ce;
        acc_mark(bits, x0i, MAX(x1i, x0i + 1));
        if (x1i <= x0i + 1) {
            float xmf = 0.5f * (x + xn) - x0fl;
            xmf = CLAMP(xmf, 0.0f, 1.0f);
            row[x0i] += d - d * xmf;
            row[x0i + 1] += d * xmf;
        } else {
            float s = 1.0f / (x1 - x0);
            float x0f = x0 - x0fl;
            float a0 = 0.5f * s * (1 - x0f) * (1 - x0f);
            float x1f = x1 - x1ce + 1;
            float am = 0.5f * s * x1f * x1f;
            row[x0i] += d * a0;
            if (x1i == x0i + 2) {
                row[x0i + 1] += d * (1 - a0 - am);
            } else {
                float a1 = s * (1.5f - x0f);
                row[x0i + 1] += d * (a1 - a0);
                for (int xi = x0i + 2; xi < x1i - 1; xi++) row[xi] += d * s;
                float a2 = a1 + (float)(x1i - x0i - 3) * s;
                row[x1i - 1] += d * (1 - a2 - am);
            }
            row[x1i] += d * am;
        }
        x = xn;
    }
}

/* any edge: split where it leaves [0, w] horizontally and clamp, so coverage to
 * the left of the canvas still flows into column 0 */
/* Add one polygon edge. Only the clip rectangle (and the buffer) is ever
 * painted, so the edge is cut to its rows, parts right of it are dropped (they
 * only affect pixels further right) and parts left of it are moved onto its
 * left side (same winding for every pixel inside). */
static void acc_line(acc_t *t, float x0, float y0, float x1, float y1) {
    if (y0 == y1) return;
    if (x0 != x0 || x1 != x1 || y0 != y0 || y1 != y1) return;
    float L = (float)MAX(t->cx0, 0), R = (float)MIN(t->cx1, t->w);
    float T = (float)MAX(t->cy0, 0), B = (float)MIN(t->cy1, t->h);
    if (R <= L || B <= T) return;
    if ((y0 <= T && y1 <= T) || (y0 >= B && y1 >= B) || (x0 >= R && x1 >= R)) return;
    if (y0 < T || y1 < T) {
        float xi = x0 + (x1 - x0) * (T - y0) / (y1 - y0);
        if (y0 < T) { x0 = xi; y0 = T; } else { x1 = xi; y1 = T; }
    }
    if (y0 > B || y1 > B) {
        float xi = x0 + (x1 - x0) * (B - y0) / (y1 - y0);
        if (y0 > B) { x0 = xi; y0 = B; } else { x1 = xi; y1 = B; }
    }
    if (x0 >= R && x1 >= R) return;
    float ts[2]; int nt = 0;
    if ((x0 < L) != (x1 < L)) ts[nt++] = (L - x0) / (x1 - x0);
    if ((x0 > R) != (x1 > R)) ts[nt++] = (R - x0) / (x1 - x0);
    if (nt == 2 && ts[0] > ts[1]) { float k = ts[0]; ts[0] = ts[1]; ts[1] = k; }
    float px = x0, py = y0;
    for (int i = 0; i <= nt; i++) {
        float qx, qy;
        if (i < nt) { qx = x0 + (x1 - x0) * ts[i]; qy = y0 + (y1 - y0) * ts[i]; }
        else { qx = x1; qy = y1; }
        if ((px + qx) * 0.5f < R) acc_seg(t, CLAMP(px, L, R), py, CLAMP(qx, L, R), qy);
        px = qx; py = qy;
    }
}

/* closed shapes wholly outside the painted area add nothing: skip them early */
static inline int acc_outside(const acc_t *t, float x0, float y0, float x1, float y1) {
    return x1 <= MAX(t->cx0, 0) || x0 >= MIN(t->cx1, t->w) || y1 <= MAX(t->cy0, 0) || y0 >= MIN(t->cy1, t->h);
}

/* composite everything accumulated so far in one colour, then clear it.
 * Rows are walked 32 cells at a time: words with no touched cell keep the
 * running coverage constant, so they are skipped (outside shapes) or filled in
 * one go (inside them). Cost follows the drawn edges, not the dirty area. */
static void acc_fill(acc_t *t, u32 *dst, u32 color, float alpha) {
    if (t->x1 <= t->x0 || t->y1 <= t->y0) { acc_reset(t); return; }
    int qx0 = MAX(t->cx0, 0), qx1 = MIN(t->cx1, t->w);
    /* coverage runs on to the clip's right side (edges beyond it are dropped) */
    int stride = t->w + 2, k0 = t->x0 >> 5, k1 = MIN((MAX(t->x1, qx1) + 31) >> 5, t->bw);
    for (int y = t->y0; y < t->y1; y++) {
        int rin = y >= t->cy0 && y < t->cy1;
        float *row = t->a + y * stride;
        u32 *bits = t->bits + y * t->bw;
        u32 *out = dst + y * t->w;
        float s = 0;
        for (int k = k0; k < k1; k++) {
            u32 m = bits[k];
            int xb = k << 5, xe = MIN(xb + 32, t->w);
            if (!m) {
                if (!rin || (s < 0.002f && s > -0.002f)) continue;
                float c = s < 0 ? -s : s;
                if (c > 1) c = 1;
                c *= alpha;
                if (c > 0.004f) for (int x = MAX(xb, qx0), xe2 = MIN(xe, qx1); x < xe2; x++) blend(out + x, color, c);
                continue;
            }
            bits[k] = 0;
            for (int i = 0; i < 32; i++) {
                int x = xb + i;
                if ((m >> i) & 1) { s += row[x]; row[x] = 0; }
                if (x >= xe || !rin || x < qx0 || x >= qx1) continue;
                float c = s < 0 ? -s : s;
                if (c > 1) c = 1;
                c *= alpha;
                if (c > 0.004f) blend(out + x, color, c);
            }
        }
    }
    acc_reset(t);
}

static void acc_poly(acc_t *t, const float *xy, int n) {
    for (int i = 0, j = n - 1; i < n; j = i++) acc_line(t, xy[2 * j], xy[2 * j + 1], xy[2 * i], xy[2 * i + 1]);
}

static void acc_quad(acc_t *t, float ax, float ay, float bx, float by, float cx, float cy, float dx, float dy) {
    acc_line(t, ax, ay, bx, by);
    acc_line(t, bx, by, cx, cy);
    acc_line(t, cx, cy, dx, dy);
    acc_line(t, dx, dy, ax, ay);
}

/* regular polygon approximating a disc; orientation matches acc_segment quads */
static void acc_disc(acc_t *t, float cx, float cy, float r, int n) {
    if (acc_outside(t, cx - r, cy - r, cx + r, cy + r)) return;
    float px = cx + r, py = cy;
    for (int k = 1; k <= n; k++) {
        double s, c;
        sincos_(-2 * PI * k / n, &s, &c);
        float qx = cx + r * (float)c, qy = cy + r * (float)s;
        acc_line(t, px, py, qx, qy);
        px = qx; py = qy;
    }
}

/* thick segment as a quad; all quads share one orientation so overlaps union */
static void acc_segment(acc_t *t, float x0, float y0, float x1, float y1, float hw) {
    float dx = x1 - x0, dy = y1 - y0;
    float len = (float)sqrt_(dx * dx + dy * dy);
    if (len < 1e-4f) return;
    if (acc_outside(t, MIN(x0, x1) - hw, MIN(y0, y1) - hw, MAX(x0, x1) + hw, MAX(y0, y1) + hw)) return;
    float nx = -dy / len * hw, ny = dx / len * hw;
    acc_quad(t, x0 + nx, y0 + ny, x1 + nx, y1 + ny, x1 - nx, y1 - ny, x0 - nx, y0 - ny);
}

static void acc_stroke(acc_t *t, const float *xy, int n, int closed, float width, int joins) {
    float hw = width * 0.5f;
    int segs = closed ? n : n - 1;
    for (int i = 0; i < segs; i++) {
        int j = (i + 1) % n;
        acc_segment(t, xy[2 * i], xy[2 * i + 1], xy[2 * j], xy[2 * j + 1], hw);
        if (joins && (closed || i > 0)) {
            /* round join only where the line bends enough to leave a visible notch */
            int h = i > 0 ? i - 1 : n - 1;
            float ax = xy[2 * i] - xy[2 * h], ay = xy[2 * i + 1] - xy[2 * h + 1];
            float bx = xy[2 * j] - xy[2 * i], by = xy[2 * j + 1] - xy[2 * i + 1];
            float d = ax * bx + ay * by, l2 = (ax * ax + ay * ay) * (bx * bx + by * by);
            if (d <= 0 || d * d < l2 * (hw > 6 ? 0.9995f : 0.997f)) acc_disc(t, xy[2 * i], xy[2 * i + 1], hw, hw > 6 ? 12 : 8);
        }
    }
}

static void acc_rect(acc_t *t, float x0, float y0, float x1, float y1) {
    acc_quad(t, x0, y1, x1, y1, x1, y0, x0, y0);
}

/* ---- plain fills -------------------------------------------------------- */
static void fill_rect(u32 *dst, int W, int H, int x0, int y0, int x1, int y1, u32 color, float alpha) {
    x0 = MAX(x0, 0); y0 = MAX(y0, 0); x1 = MIN(x1, W); y1 = MIN(y1, H);
    for (int y = y0; y < y1; y++) {
        u32 *row = dst + y * W;
        if (alpha >= 0.996f) for (int x = x0; x < x1; x++) row[x] = color | 0xff000000u;
        else for (int x = x0; x < x1; x++) blend(row + x, color, alpha);
    }
}

/* ---- text --------------------------------------------------------------- */
#include "font_data.h"

static int font_pick(int bold, float px) {
    int best = 0;
    float bd = 1e9f;
    for (int i = 0; i < FONT_COUNT; i++) {
        if (fonts[i].bold != bold) continue;
        float d = fonts[i].size - px;
        if (d < 0) d = -d * 1.2f;   /* prefer slightly larger over smaller */
        if (d < bd) { bd = d; best = i; }
    }
    return best;
}

static inline int glyph_index(u8 c) {
    if (c >= 32 && c < 127) return c - 32;
    if (c == 0xb0) return 95;
    return '?' - 32;
}

static float text_width(int f, const char *s) {
    u32 w = 0;
    for (; *s; s++) w += glyphs[fonts[f].first + glyph_index((u8)*s)].adv64;
    return w / 64.0f;
}

static void draw_text(u32 *dst, int W, int H, int f, float x, float y, const char *s, u32 color, float alpha) {
    float pen = x;
    int by = (int)round_(y);
    for (; *s; s++) {
        const glyph_t *g = &glyphs[fonts[f].first + glyph_index((u8)*s)];
        int gx = (int)round_(pen) + g->x, gy = by + g->y;
        const u8 *bits = glyph_bits + g->off;
        for (int r = 0; r < g->h; r++) {
            int yy = gy + r;
            if (yy < 0 || yy >= H) continue;
            u32 *row = dst + yy * W;
            for (int c = 0; c < g->w; c++) {
                int xx = gx + c;
                if (xx < 0 || xx >= W) continue;
                u8 m = bits[r * g->w + c];
                if (m) blend(row + xx, color, m * (1.0f / 255) * alpha);
            }
        }
        pen += g->adv64 / 64.0f;
    }
}

/* text with a soft outline so it reads on any background */
static void draw_text_halo(u32 *dst, int W, int H, int f, float x, float y, const char *s, u32 color, u32 halo, float r) {
    int k = r < 1.5f ? 1 : 2;
    float step = r / k;
    for (int dy = -k; dy <= k; dy++)
        for (int dx = -k; dx <= k; dx++)
            if ((dx || dy) && dx * dx + dy * dy <= k * k + 1)
                draw_text(dst, W, H, f, x + dx * step, y + dy * step, s, halo, 0.55f);
    draw_text(dst, W, H, f, x, y, s, color, 1);
}
