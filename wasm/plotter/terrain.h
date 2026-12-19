/* Terrain relief: hill shading from the server's osm/relief/{z}/{x}/{y}.bin
 * tiles (osm-cache/tile-cache.py makes them from Mapzen's Terrarium elevation
 * tiles). Each tile is 256 x 256 shade bytes, 180 for flat ground; the map
 * drawn so far is lightened or darkened by it, before the overlays and labels. */

#define RELIEF_SLOTS 64
#define RELIEF_MAXZ 12
typedef struct { u8 state, z; u32 x, y; u32 used; double retry_ms; u8 *px; } rtile_t;   /* state 1 asked, 2 have, 3 failed */
static rtile_t rtiles[RELIEF_SLOTS];
static u32 relief_epoch;
static int relief_inflight, relief_used;

static int relief_active(void) { return (map_layers & ML_RELIEF) && osm_url[0] && V.z >= 4; }
static int relief_tz(void) { int z = (int)floor_(V.z + 0.3); return CLAMP(z, 3, RELIEF_MAXZ); }

static rtile_t *rtile_find(int z, u32 x, u32 y) {
    for (int i = 0; i < RELIEF_SLOTS; i++) { rtile_t *t = &rtiles[i]; if (t->state && t->z == z && t->x == x && t->y == y) return t; }
    return 0;
}

static rtile_t *rtile_slot(void) {
    rtile_t *best = 0;
    for (int i = 0; i < RELIEF_SLOTS; i++) {
        rtile_t *t = &rtiles[i];
        if (!t->state) return t;
        if (t->state != 1 && t->used != relief_epoch && (!best || t->used < best->used)) best = t;
    }
    if (best) { xfree(best->px); best->px = 0; best->state = 0; }
    return best;
}

/* every frame: ask for the visible tiles, centre first */
static void relief_pump(void) {
    if (!relief_active()) return;
    relief_epoch++;
    int z = relief_tz();
    double n = (double)(1 << z);
    int x0 = (int)floor_(V.vx0 * n), x1 = (int)floor_((V.vx0 + V.W / V.scale) * n);
    int y0 = CLAMP((int)floor_(V.vy0 * n), 0, (1 << z) - 1), y1 = CLAMP((int)floor_((V.vy0 + V.H / V.scale) * n), 0, (1 << z) - 1);
    if (x1 - x0 > 15) x1 = x0 + 15;
    double cxn = V.cx * n - 0.5, cyn = V.cy * n - 0.5;
    for (;;) {
        if (relief_inflight >= 4) return;
        int bx = 0, by = 0; double bd = 1e30;
        for (int ty = y0; ty <= y1; ty++)
            for (int tx = x0; tx <= x1; tx++) {
                rtile_t *t = rtile_find(z, wrap_x(tx, z), (u32)ty);
                if (t) { t->used = relief_epoch; if (t->state != 3 || now_ms < t->retry_ms) continue; }
                double d = (tx - cxn) * (tx - cxn) + (ty - cyn) * (ty - cyn);
                if (d < bd) { bd = d; bx = tx; by = ty; }
            }
        if (bd >= 1e30) return;
        u32 wx = wrap_x(bx, z);
        rtile_t *t = rtile_find(z, wx, (u32)by);
        if (!t) t = rtile_slot();
        if (!t) return;
        char url[160]; sb_t b; sb_init(&b, url, sizeof(url));
        sb_s(&b, osm_url); sb_s(&b, "/relief/"); sb_i(&b, z); sb_c(&b, '/'); sb_i(&b, wx); sb_c(&b, '/'); sb_i(&b, by); sb_s(&b, ".bin");
        t->state = 1; t->z = (u8)z; t->x = wx; t->y = (u32)by; t->used = relief_epoch;
        relief_inflight++;
        request(F_RELIEF, (u32)(t - rtiles), url, 0);
    }
}

static void relief_loaded(u32 idx, char *buf, u32 len, int status) {
    if (idx < RELIEF_SLOTS && rtiles[idx].state == 1) {
        rtile_t *t = &rtiles[idx];
        if (relief_inflight > 0) relief_inflight--;
        if (status >= 200 && status < 300 && len == 65536) { t->px = (u8 *)buf; buf = 0; t->state = 2; base_dirty = 1; }
        else if (status == 404) t->state = 2;   /* none: flat */
        else { t->state = 3; t->retry_ms = now_ms + 30000; }
    }
    xfree(buf);
}

/* the tile holding (wx, wy) at the relief zoom, or an ancestor standing in for it */
static const rtile_t *relief_tile(int z, double wx, double wy, int *tz) {
    for (int k = 0; k <= 5 && z - k >= 0; k++) {
        int zz = z - k; double n = (double)(1 << zz);
        const rtile_t *t = rtile_find(zz, wrap_x((int)floor_(wx * n), zz), (u32)CLAMP((int)floor_(wy * n), 0, (1 << zz) - 1));
        if (t && t->state == 2 && t->px) { *tz = zz; return t; }
    }
    return 0;
}

/* shade BASE inside the region; in dark mode the shading is mirrored, since the
 * dark map inverts lightness afterwards */
static void relief_draw(int x0, int y0, int x1, int y1) {
    relief_used = 0;
    if (!relief_active()) return;
    x0 = MAX(x0, 0); y0 = MAX(y0, 0); x1 = MIN(x1, V.W); y1 = MIN(y1, V.H);
    if (x1 <= x0 || V.W > 8192) return;
    int z = relief_tz(), strength = V.z < 7 ? 200 : V.z < 10 ? 240 : 200;
    /* On a high-density screen the shading is worked out once per 2 x 2 pixels:
     * it is soft anyway, and that is a quarter of the work at 4K. */
    int st = V.dpr >= 1.5f ? 2 : 1;
    static u16 kb[8192];   /* the shading factor of each pixel in the row, 256 = unchanged */
    for (int y = y0; y < y1; y += st) {
        double wy = V.vy0 + (y + 0.5 * st) / V.scale;
        int any = 0, x = x0;
        while (x < x1) {
            double wx = V.vx0 + (x + 0.5) / V.scale;
            wx -= floor_(wx);
            int tz;
            const rtile_t *t = relief_tile(z, wx, wy, &tz);
            double n = (double)(1 << tz);
            /* the run of pixels inside this tile column */
            double tx_end = (floor_(wx * n) + 1) / n;
            int xe = x + (int)((tx_end - wx) * V.scale) + 1;
            if (xe > x1) xe = x1;
            if (!t) { for (int px = x; px < xe; px++) kb[px] = 256; x = xe; continue; }
            any = 1;
            double fy = (wy * n - floor_(wy * n)) * 256 - 0.5;
            int iy = (int)floor_(fy); int wyf = (int)((fy - iy) * 256);
            int ya = CLAMP(iy, 0, 255), yb = CLAMP(iy + 1, 0, 255);
            const u8 *ra = t->px + ya * 256, *rb = t->px + yb * 256;
            /* x through the tile in 16.16 fixed point */
            s64 fx = (s64)(((wx * n - floor_(wx * n)) * 256 - 0.5) * 65536), dfx = (s64)(n * 256 / V.scale * 65536);
            for (int px = x; px < xe; px += st, fx += dfx * st) {
                int ix = (int)(fx >> 16); int wxf = (int)((fx >> 8) & 255);
                if (fx < 0) { ix = 0; wxf = 0; }
                int xa = MIN(ix, 255), xb = MIN(ix + 1, 255);
                int top = ra[xa] * (256 - wxf) + ra[xb] * wxf, bot = rb[xa] * (256 - wxf) + rb[xb] * wxf;
                int sh = (top * (256 - wyf) + bot * wyf) >> 16;   /* 0..255, 180 flat */
                int d = (sh - 180) * strength >> 8;
                if (dark_map) d = -d;
                int k = d > -3 && d < 3 ? 256 : CLAMP(256 + d * 2, 120, 420);
                kb[px] = (u16)k; if (st == 2 && px + 1 < xe) kb[px + 1] = (u16)k;
            }
            x = xe;
        }
        if (!any) continue;
        relief_used = 1;
        for (int yy = y; yy < y + st && yy < y1; yy++) {
            u32 *row = BASE + yy * V.W;
            for (int px = x0; px < x1; px++) {
                int k = kb[px];
                if (k == 256) continue;
                u32 v = row[px];
                int r = (int)(v & 255) * k >> 8, g = (int)(v >> 8 & 255) * k >> 8, b = (int)(v >> 16 & 255) * k >> 8;
                row[px] = (v & 0xff000000u) | (u32)MIN(r, 255) | (u32)MIN(g, 255) << 8 | (u32)MIN(b, 255) << 16;
            }
        }
    }
}
