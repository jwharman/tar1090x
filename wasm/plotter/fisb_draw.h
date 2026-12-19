/* FIS-B map layer: gridded weather, advisory outlines and station symbols drawn
 * into the base image (so they pan with the map), hit testing, and the details
 * text for what was clicked. Colours follow html/fisb.js. */

#define H3(r, g, b) RGB((r) * 17, (g) * 17, (b) * 17)
static const u32 RADAR_C[8] = { 0, 0, H3(5, 13, 5), H3(1, 8, 1), H3(15, 14, 0), H3(15, 9, 0), H3(14, 0, 0), H3(13, 0, 13) };
static const u32 LIGHTNING_C[8] = { 0, H3(15, 13, 0), H3(15, 11, 0), H3(15, 8, 0), H3(15, 5, 0), H3(14, 2, 0), H3(13, 0, 13), 0 };
static const u32 CLOUD_C[16] = { 0, H3(4, 2, 5), H3(4, 4, 10), H3(3, 6, 13), H3(2, 9, 13), H3(1, 11, 11), H3(2, 12, 8), H3(6, 13, 4),
                                 H3(10, 13, 2), H3(13, 12, 2), H3(15, 10, 2), H3(15, 7, 1), H3(14, 3, 1), H3(11, 1, 2), H3(13, 3, 12), 0 };
static const u32 ICING_C[8] = { 0, H3(11, 14, 15), H3(7, 11, 15), H3(3, 6, 13), H3(10, 0, 12), H3(2, 0, 8), 0, 0 };
static const u32 TURB_C[16] = { 0, 0, H3(12, 15, 7), H3(14, 13, 3), H3(15, 11, 3), H3(15, 9, 3), H3(15, 7, 2), H3(15, 5, 2), H3(15, 0, 2),
                                H3(14, 0, 1), H3(11, 0, 1), H3(9, 0, 1), H3(7, 0, 1), H3(5, 0, 0), H3(4, 0, 0), 0 };
static const u32 CAT_C[5] = { H3(9, 9, 9), H3(2, 10, 2), H3(2, 7, 14), H3(14, 2, 2), H3(13, 2, 13) };
static const u32 PIREP_C[4] = { H3(9, 11, 13), H3(15, 14, 0), H3(15, 9, 0), H3(14, 0, 0) };
static const char *CAT_NAMES[5] = { "", "VFR", "MVFR", "IFR", "LIFR" };

static u32 area_color(const freport_t *r, const fshape_t *s) {
    if (r->pid == 14) {
        static const u32 ga[8] = { H3(8, 8, 8), H3(13, 8, 0), H3(13, 10, 0), H3(8, 8, 8), H3(3, 8, 14), H3(4, 11, 13), H3(12, 4, 12), H3(10, 6, 3) };
        return s->element ? ga[s->element - 1] : H3(8, 8, 8);
    }
    switch (r->pid) {
    case 8: case 18: case 19: return H3(14, 2, 2);
    case 11: return H3(13, 9, 0);
    case 12: return H3(14, 6, 0);
    case 15: return H3(10, 4, 12);
    case 16: case 17: return H3(10, 6, 3);
    }
    return H3(8, 8, 8);
}
static int shape_active(const fshape_t *s, double now) {
    if (!(s->start_ms > 0) && !(s->stop_ms > 0)) return 1;
    return (s->start_ms > 0 ? s->start_ms : 0) <= now && (!(s->stop_ms > 0) || now < s->stop_ms);
}

/* screen position of lat, lon */
static float sxf(double lon) { return (float)((merc_x(lon) - V.vx0) * V.scale); }
static float syf(double lat) { return (float)((merc_y(lat) - V.vy0) * V.scale); }

static void rfill(float x0, float y0, float x1, float y1, u32 c, float a) {
    int ix0 = (int)MAX(x0, (float)reg_x0), iy0 = (int)MAX(y0, (float)reg_y0);
    int ix1 = (int)MIN(x1, (float)MIN(reg_x1, V.W)), iy1 = (int)MIN(y1, (float)MIN(reg_y1, V.H));
    if (ix1 > ix0 && iy1 > iy0) fill_rect(BASE, V.W, V.H, ix0, iy0, ix1, iy1, c, a);
}

/* north edge, west edge and bin size of a grid block, degrees */
static void block_bounds(u32 block, int scale, int south, double *north, double *west, double *blat, double *blon) {
    int mult = scale == 1 ? 5 : scale == 2 ? 9 : 1;
    u32 row = block / 450;
    double w = (block % 450) * 0.8;
    if (w >= 180) w -= 360;
    int wide = block >= 405000 ? 2 : 1;
    *blat = mult / 60.0; *blon = 1.5 * mult * wide / 60.0;
    *north = south ? -(double)row * 4 / 60 : (row + 1) * 4 / 60.0;
    *west = w;
}
/* the regional radar block at a point, for leaving CONUS radar out under it */
static int regional_at(double lat, double lon) {
    if (lat < 0) return 0;
    u32 row = (u32)(lat * 15), col = (u32)((lon < 0 ? lon + 360 : lon) / 0.8);
    if (row >= 900) col &= ~1u;
    fblock_t *b = fblock_find(0, row * 450 + col, 0);
    return b != 0;
}

static void draw_grid_product(int gi, const u32 *colors, int cmask, float alpha, int min_px, int icing) {
    double vn = merc_lat(V.vy0 + reg_y0 / V.scale), vs = merc_lat(V.vy0 + MIN(reg_y1, V.H) / V.scale);
    double vw = merc_lon(V.vx0 + reg_x0 / V.scale), ve = merc_lon(V.vx0 + MIN(reg_x1, V.W) / V.scale);
    int levels = gi == 2 || gi == 3 || gi == 5 || gi == 6, has63 = 0;
    fview_update();
    if (gi == 1) for (u32 i = 0; i < fview_n && !has63; i++) has63 = fblocks[fview[i]].gi == 0;
    for (u32 i = 0; i < fview_n; i++) {
        fblock_t *b = &fblocks[fview[i]];
        if (b->gi != gi || !b->has_bins) continue;
        if (levels && b->alt != fisb_alt) continue;
        double north, west, blat, blon;
        block_bounds(b->block, b->scale, b->south, &north, &west, &blat, &blon);
        double southe = north - 4 * blat, east = west + 32 * blon;
        if (southe > vn || north < vs || west > ve || east < vw) continue;
        float x0 = sxf(west), dx = (sxf(east) - x0) / 32;
        float ys[5];
        for (int r = 0; r < 5; r++) ys[r] = (float)round_(syf(north - r * blat));
        for (int r = 0; r < 4; r++) {
            for (int c = 0; c < 32;) {
                u8 v = b->bins[r * 32 + c];
                int e = c + 1;
                while (e < 32 && b->bins[r * 32 + e] == v) e++;
                u32 col = colors[icing ? (v >> 3) & 7 : v & cmask];
                if (col) {
                    for (int k = c; k < e;) {
                        int k2 = k;
                        /* CONUS radar leaves room for the finer regional image */
                        if (has63) {
                            while (k2 < e && !regional_at(north - (r + 0.5) * blat, west + (k2 + 0.5) * blon)) k2++;
                            if (k2 == k) { k++; continue; }
                        } else k2 = e;
                        float x = (float)round_(x0 + k * dx), w = (float)round_(x0 + k2 * dx) - x, y = ys[r], h = ys[r + 1] - y;
                        if (w < min_px) { x -= (min_px - w) / 2; w = (float)min_px; }
                        if (h < min_px) { y -= (min_px - h) / 2; h = (float)min_px; }
                        if (min_px) rfill(x - 1, y - 1, x + w + 1, y + h + 1, RGB(34, 34, 34), 1);
                        rfill(x, y, x + w, y + h, col, alpha);
                        if (icing && dx > 5 && (v >> 6) % 3 > 0)
                            for (int q = k; q < k2; q++) { float cx = (float)round_(x0 + (q + 0.5f) * dx); rfill(cx - 1, y + h / 2 - 1, cx + 2, y + h / 2 + 2, H3(14, 0, 0), 1); }
                        k = k2;
                    }
                }
                c = e;
            }
        }
    }
}

/* outline of a shape in screen space; returns the point count */
static int shape_screen(const fshape_t *s, float *xy, int cap) {
    if (s->shape == SH_CIRCLE) {
        int n = MIN(cap, 48);
        for (int k = 0; k < n; k++) {
            double la, lo;
            gc_dest(s->clat, s->clon, s->rnm, 360.0 * k / n, &la, &lo);
            xy[2 * k] = sxf(lo); xy[2 * k + 1] = syf(la);
        }
        return n;
    }
    int n = MIN(cap, (int)s->npts);
    for (int k = 0; k < n; k++) { xy[2 * k] = sxf(s->pts[2 * k + 1]); xy[2 * k + 1] = syf(s->pts[2 * k]); }
    return n;
}

static void draw_areas(double now) {
    static float xy[2 * 256];
    float u = V.dpr;
    for (u32 i = 0; i < freport_n; i++) {
        freport_t *r = &freports[i];
        if (!r->used) continue;
        const fshape_t *prev = 0;
        for (int k = 0; k < r->nshapes; k++) {
            const fshape_t *s = &r->shapes[k];
            if (s->shape == SH_NONE || s->shape == SH_POINT) continue;
            int active = shape_active(s, now);
            if (r->pid == 14 && !active) continue;   /* G-AIRMET: the current snapshot only */
            /* the same outline at another altitude band */
            if (prev && prev->shape == s->shape && prev->npts == s->npts && prev->element == s->element
                && (s->shape == SH_CIRCLE ? prev->clat == s->clat && prev->clon == s->clon : !__builtin_memcmp(prev->pts, s->pts, s->npts * 2 * sizeof(float)))) continue;
            prev = s;
            int n = shape_screen(s, xy, 256);
            if (n < 2) continue;
            float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
            for (int q = 0; q < n; q++) { x0 = MIN(x0, xy[2 * q]); x1 = MAX(x1, xy[2 * q]); y0 = MIN(y0, xy[2 * q + 1]); y1 = MAX(y1, xy[2 * q + 1]); }
            if (x1 < reg_x0 - 4 || x0 > reg_x1 + 4 || y1 < reg_y0 - 4 || y0 > reg_y1 + 4) continue;
            u32 c = area_color(r, s);
            int closed = s->shape != SH_LINE;
            if (closed && n >= 3) { acc_poly(&ACC, xy, n); acc_fill(&ACC, BASE, c, active ? 0.10f : 0.03f); }
            acc_stroke(&ACC, xy, n, closed, (active ? 2.0f : 1.2f) * u, 1);
            acc_fill(&ACC, BASE, c, active ? 0.9f : 0.45f);
        }
    }
}

static void diamond(float x, float y, float r, u32 fill, u32 edge) {
    float pts[8] = { x, y - r, x + r, y, x, y + r, x - r, y };
    acc_poly(&ACC, pts, 4); acc_fill(&ACC, BASE, edge, 1);
    float q = r - 1.3f * V.dpr;
    float in[8] = { x, y - q, x + q, y, x, y + q, x - q, y };
    acc_poly(&ACC, in, 4); acc_fill(&ACC, BASE, fill, 1);
}

static int on_screen(float x, float y, float m) { return x > reg_x0 - m && x < MIN(reg_x1, V.W) + m && y > reg_y0 - m && y < MIN(reg_y1, V.H) + m; }

static void draw_symbols(void) {
    float u = V.dpr;
    if (fisb_layers & FL_METAR) {
        for (u32 i = 0; i < ftext_n; i++) {
            ftext_t *t = &ftexts[i];
            if (t->kind != TK_METAR && !(t->kind == TK_TAF && !metar_of(t->id))) continue;
            float lat, lon;
            if (!station_pos(t->id, &lat, &lon)) continue;
            float x = sxf(lon), y = syf(lat), r = (t->kind == TK_METAR ? 5 : 3) * u;
            if (!on_screen(x, y, r + 2)) continue;
            acc_disc(&ACC, x, y, r + 1 * u, 16); acc_fill(&ACC, BASE, RGB(34, 34, 34), 1);
            acc_disc(&ACC, x, y, r, 16); acc_fill(&ACC, BASE, t->kind == TK_METAR ? CAT_C[t->cat] : CAT_C[0], t->kind == TK_METAR ? 1 : 0.7f);
        }
    }
    if (fisb_layers & FL_PIREP) {
        for (u32 i = 0; i < ftext_n; i++) {
            ftext_t *t = &ftexts[i];
            if (t->kind != TK_PIREP || !t->has_pos) continue;
            float x = sxf(t->lon), y = syf(t->lat), r = (t->urgent ? 8 : 6) * u;
            if (on_screen(x, y, r + 2)) diamond(x, y, r, PIREP_C[t->sev & 3], RGB(20, 20, 20));
        }
    }
    if (fisb_layers & FL_STATIONS) {
        for (int i = 0; i < MAX_FSTATIONS; i++) {
            if (!fstations[i].used) continue;
            float x = sxf(fstations[i].lon), y = syf(fstations[i].lat), r = 6 * u;
            if (!on_screen(x, y, r + 2)) continue;
            float pts[6] = { x, y - r, x + r * 0.9f, y + r * 0.6f, x - r * 0.9f, y + r * 0.6f };
            acc_poly(&ACC, pts, 3); acc_fill(&ACC, BASE, RGB(255, 255, 255), 0.9f);
            float q = r - 1.6f * u;
            float in[6] = { x, y - q, x + q * 0.9f, y + q * 0.6f, x - q * 0.9f, y + q * 0.6f };
            acc_poly(&ACC, in, 3); acc_fill(&ACC, BASE, RGB(34, 34, 34), 1);
        }
    }
}

/* everything FIS-B, into BASE over the region being drawn */
static void fisb_draw(void) {
    if (!fisb_on) return;
    double now = fb_wall();
    if (fisb_layers & FL_RADAR) { draw_grid_product(1, RADAR_C, 7, 0.65f, 0, 0); draw_grid_product(0, RADAR_C, 7, 0.65f, 0, 0); }
    if (fisb_layers & FL_CLOUDS) draw_grid_product(4, CLOUD_C, 15, 0.6f, 0, 0);
    if (fisb_layers & FL_ICING) { draw_grid_product(2, ICING_C, 7, 0.6f, 0, 1); draw_grid_product(3, ICING_C, 7, 0.6f, 0, 1); }
    if (fisb_layers & FL_TURB) { draw_grid_product(5, TURB_C, 15, 0.6f, 0, 0); draw_grid_product(6, TURB_C, 15, 0.6f, 0, 0); }
    if (fisb_layers & FL_LIGHTNING) draw_grid_product(7, LIGHTNING_C, 7, 1, (int)(6 * V.dpr), 0);
    if (fisb_layers & FL_AREAS) draw_areas(now);
    draw_symbols();
}

/* ---- what was clicked ------------------------------------------------------------ */
enum { FS_NONE, FS_AIRPORT, FS_PIREP, FS_AREAS, FS_STATION };
static int fsel;
static char fsel_id[8];
static u32 fsel_keys[12];
static int fsel_n;

/* select 2: remember the item under the pointer for the tooltip (areas excluded) */
static int fhov_kind; static u32 fhov_key; static char fhov_id[8];
static int fisb_hit(float x, float y, int select) {
    if (select == 2) fhov_kind = 0;
    if (!fisb_on) return 0;
    float u = V.dpr, best = (10 * u) * (10 * u);
    int kind = 0; u32 key = 0; const char *id = 0;
    if (fisb_layers & FL_PIREP)
        for (u32 i = 0; i < ftext_n; i++) {
            ftext_t *t = &ftexts[i];
            if (t->kind != TK_PIREP || !t->has_pos) continue;
            float dx = sxf(t->lon) - x, dy = syf(t->lat) - y, d = dx * dx + dy * dy;
            if (d < best) { best = d; kind = FS_PIREP; key = t->keyh; }
        }
    if (fisb_layers & FL_METAR)
        for (u32 i = 0; i < ftext_n; i++) {
            ftext_t *t = &ftexts[i];
            if (t->kind != TK_METAR && t->kind != TK_TAF) continue;
            float lat, lon;
            if (!station_pos(t->id, &lat, &lon)) continue;
            float dx = sxf(lon) - x, dy = syf(lat) - y, d = dx * dx + dy * dy;
            if (d < best) { best = d; kind = FS_AIRPORT; id = t->id; }
        }
    if (fisb_layers & FL_STATIONS)
        for (int i = 0; i < MAX_FSTATIONS; i++) {
            if (!fstations[i].used) continue;
            float dx = sxf(fstations[i].lon) - x, dy = syf(fstations[i].lat) - y, d = dx * dx + dy * dy;
            if (d < best) { best = d; kind = FS_STATION; key = (u32)i; }
        }
    if (!kind && (fisb_layers & FL_AREAS)) {
        static float xy[2 * 256];
        double now = fb_wall();
        int n = 0;
        for (u32 i = 0; i < freport_n && n < 12; i++) {
            freport_t *r = &freports[i];
            if (!r->used) continue;
            int in = 0;
            for (int k = 0; k < r->nshapes && !in; k++) {
                const fshape_t *s = &r->shapes[k];
                if (s->shape != SH_POLYGON && s->shape != SH_CIRCLE) continue;
                if (r->pid == 14 && !shape_active(s, now)) continue;
                int np = shape_screen(s, xy, 256);
                for (int a = 0, b = np - 1; a < np; b = a++)
                    if ((xy[2 * a + 1] > y) != (xy[2 * b + 1] > y)
                        && x < (xy[2 * b] - xy[2 * a]) * (y - xy[2 * a + 1]) / (xy[2 * b + 1] - xy[2 * a + 1]) + xy[2 * a]) in = !in;
            }
            if (in) { if (select == 1) fsel_keys[n] = r->keyh; n++; }
        }
        if (n) { if (select == 1) { fsel = FS_AREAS; fsel_n = n; } return 2; }
        return 0;
    }
    if (!kind) return 0;
    if (select == 2) { fhov_kind = kind; fhov_key = key; if (id) scpy(fhov_id, id, sizeof(fhov_id)); return 1; }
    if (select) {
        fsel = kind; fsel_keys[0] = key; fsel_n = 1;
        if (id) scpy(fsel_id, id, sizeof(fsel_id));
    }
    return 1;
}

/* details text of the selection, lines separated by \n; a line starting \x01 is a heading */
static void ds_s(dstr_t *s, const char *t) { for (; *t; t++) ds_c(s, *t); }
static void ds_line(dstr_t *s, const char *head, const char *t) { if (s->n) ds_c(s, '\n'); if (head) { ds_c(s, 1); ds_s(s, head); ds_c(s, '\n'); } ds_s(s, t); }
static void hazard(char *out, u32 cap, const char *v) {
    static const char *from[] = { "NEG", "TRACE", "TRC", "LGT", "MOD", "SEV", "EXTRM", "HVY", "ISO", "OCNL", "INTMT", "CONT", "CONS", "CAT", "CHOP", "LLWS", "CLR", "RIME", "MX" };
    static const char *to[] = { "none", "trace", "trace", "light", "moderate", "severe", "extreme", "heavy", "isolated", "occasional", "intermittent",
                                "continuous", "continuous", "clear-air turbulence", "chop", "low-level wind shear", "clear ice", "rime ice", "mixed ice" };
    sb_t b; sb_init(&b, out, cap);
    int changed = 0;
    for (const char *p = v; *p;) {
        while (*p == ' ') p++;
        if (!*p) break;
        char tok[24]; u32 n = 0, m = 0; char clean[24];
        while (*p && *p != ' ') { if (n + 1 < sizeof(tok)) tok[n++] = *p; p++; }
        tok[n] = 0;
        for (u32 i = 0; i < n; i++) if (tok[i] >= 'A' && tok[i] <= 'Z' && m + 1 < sizeof(clean)) clean[m++] = tok[i];
        clean[m] = 0;
        const char *rep = 0;
        for (u32 k = 0; k < sizeof(from) / sizeof(from[0]); k++) if (seq(clean, from[k])) rep = to[k];
        if (b.n) sb_c(&b, ' ');
        if (rep) { sb_s(&b, rep); changed = 1; } else sb_s(&b, tok);
    }
    if (changed) { sb_s(&b, " ("); sb_s(&b, v); sb_c(&b, ')'); }
    else { sb_init(&b, out, cap); sb_s(&b, v); }
}
static int fd_compact;   /* tooltip: leave out winds aloft, bulletin time and the raw PIREP */
static int fisb_details(dstr_t *s) {
    char line[300]; sb_t b;
    if (fsel == FS_AIRPORT) {
        ftext_t *m = metar_of(fsel_id), *t = taf_of(fsel_id);
        if (!m && !t) return 0;
        sb_init(&b, line, sizeof(line)); sb_s(&b, fsel_id);
        if (m && m->cat) { sb_s(&b, "  "); sb_s(&b, CAT_NAMES[m->cat]); }
        if (m) { sb_s(&b, "  METAR"); ds_line(s, line, m->text); }
        if (t) {
            if (!m) { sb_s(&b, "  TAF"); ds_line(s, line, t->text); }
            else ds_line(s, "TAF", t->text);
        }
        for (u32 i = 0; i < ftext_n && !fd_compact; i++) {
            ftext_t *w = &ftexts[i];
            if (w->kind != TK_WINDS) continue;
            if (!seq(w->id, fsel_id) && !(slen(w->id) == 3 && fsel_id[0] == 'K' && seq(w->id, fsel_id + 1))) continue;
            ds_line(s, "Winds aloft", w->text);
        }
        return 1;
    }
    if (fsel == FS_PIREP) {
        ftext_t *t = 0;
        for (u32 i = 0; i < ftext_n && !t; i++) if (ftexts[i].kind == TK_PIREP && ftexts[i].keyh == fsel_keys[0]) t = &ftexts[i];
        if (!t) return 0;
        static pirep_t p;
        pirep_parse(t->text, &p);
        sb_init(&b, line, sizeof(line));
        sb_s(&b, p.urgent ? "Urgent pilot report" : "Pilot report");
        if (p.station[0]) { sb_s(&b, " - "); sb_s(&b, p.station); }
        ds_line(s, line, "");
        s->n--; s->p[s->n] = 0;
        static const char *labels[PF_N] = { "Location", "Observation time", "Altitude", "Aircraft type", "Sky conditions", "Weather", "Temperature", "Wind", "Turbulence", "Icing", "Remarks" };
        if (p.issued[0] && !fd_compact) { sb_init(&b, line, sizeof(line)); sb_s(&b, "Bulletin time: "); sb_s(&b, p.issued); ds_line(s, 0, line); }
        for (int k = 0; k < PF_N; k++) {
            if (!p.f[k][0]) continue;
            sb_init(&b, line, sizeof(line)); sb_s(&b, labels[k]); sb_s(&b, ": ");
            if (k == 2 && p.alt_ft >= 0) { sb_thou(&b, p.alt_ft); sb_s(&b, " ft MSL (FL"); sb_s(&b, p.f[k]); sb_c(&b, ')'); }
            else if (k == 8 || k == 9) { char h[200]; hazard(h, sizeof(h), p.f[k]); sb_s(&b, h); }
            else sb_s(&b, p.f[k]);
            ds_line(s, 0, line);
        }
        if (!fd_compact) ds_line(s, "Report", t->text);
        return 1;
    }
    if (fsel == FS_STATION) {
        fstation_t *g = &fstations[fsel_keys[0] % MAX_FSTATIONS];
        if (!g->used) return 0;
        sb_init(&b, line, sizeof(line));
        sb_f(&b, g->lat, 4); sb_s(&b, ", "); sb_f(&b, g->lon, 4);
        sb_s(&b, "\nSite #"); sb_i(&b, g->site); sb_s(&b, "   "); sb_thou(&b, g->uplinks); sb_s(&b, " uplinks   last ");
        fmt_utc(&b, g->rx_ms, 0);
        ds_line(s, "FIS-B ground station", line);
        return 1;
    }
    if (fsel == FS_AREAS) {
        int any = 0;
        double now = fb_wall();
        for (int q = 0; q < fsel_n; q++)
            for (u32 i = 0; i < freport_n; i++) {
                freport_t *r = &freports[i];
                if (!r->used || r->keyh != fsel_keys[q]) continue;
                sb_init(&b, line, sizeof(line));
                sb_s(&b, product_name(r->pid));
                if (r->loc[0]) { sb_c(&b, ' '); sb_s(&b, r->loc); }
                const fshape_t *sh = 0;
                for (int k = 0; k < r->nshapes; k++) if (r->shapes[k].shape != SH_POINT && (!sh || shape_active(&r->shapes[k], now))) sh = &r->shapes[k];
                if (sh) {
                    if (sh->element) { sb_c(&b, ' '); sb_s(&b, GA_ELEMENTS[sh->element - 1]); }
                    for (int c = 0; c < 9; c++) if (sh->cond & (1 << c)) { sb_c(&b, ' '); sb_s(&b, GA_COND[c]); }
                    int alts = sh->hi > 0 && (r->pid != 14 || sh->element == 2 || sh->element == 5 || sh->element == 6);
                    if (alts) {
                        sb_s(&b, "   ");
                        if (sh->lo != sh->hi) { if (sh->lo > 0) { sb_thou(&b, (s64)sh->lo); sb_s(&b, " ft"); } else sb_s(&b, sh->agl ? "SFC" : "0 ft"); sb_s(&b, " - "); }
                        sb_thou(&b, (s64)sh->hi); sb_s(&b, " ft");
                    }
                    if (sh->start_ms > 0 || sh->stop_ms > 0) {
                        sb_s(&b, "\n");
                        if (sh->start_ms > 0) fmt_utc(&b, sh->start_ms, 1);
                        sb_s(&b, " to ");
                        if (sh->stop_ms > 0) fmt_utc(&b, sh->stop_ms, 1);
                    }
                }
                ds_line(s, line, r->text ? r->text : "(no text received yet)");
                any = 1;
            }
        return any;
    }
    return 0;
}

/* one line for the info panel */
static void fisb_summary(sb_t *b) {
    int metars = 0, pireps = 0, reports = 0;
    for (u32 i = 0; i < ftext_n; i++) { metars += ftexts[i].kind == TK_METAR; pireps += ftexts[i].kind == TK_PIREP; }
    for (u32 i = 0; i < freport_n; i++) reports += freports[i].used;
    sb_s(b, "FIS-B ");
    if (!fisb_uplinks) { sb_s(b, "waiting for uplinks"); return; }
    sb_i(b, metars); sb_s(b, " METAR, "); sb_i(b, pireps); sb_s(b, " PIREP, "); sb_i(b, reports); sb_s(b, " notices");
    double newest = MAX(grid_newest[0], grid_newest[1]);
    if (newest > 0) { sb_s(b, ", radar "); fmt_utc(b, newest, 0); }
}

/* text listing of the store, for tests/test_fisb_wasm.js */
static dstr_t fisb_dump_s;
static const char *fisb_dump(void) {
    dstr_t *s = &fisb_dump_s;
    s->n = 0;
    char line[160]; sb_t b;
    for (u32 i = 0; i < ftext_n; i++) {
        ftext_t *t = &ftexts[i];
        sb_init(&b, line, sizeof(line));
        if (t->kind == TK_METAR) { sb_s(&b, "M "); sb_s(&b, t->id); sb_c(&b, ' '); sb_s(&b, CAT_NAMES[t->cat][0] ? CAT_NAMES[t->cat] : "-"); }
        else if (t->kind == TK_TAF) { sb_s(&b, "T "); sb_s(&b, t->id); }
        else if (t->kind == TK_WINDS) { sb_s(&b, "W "); sb_s(&b, t->id); }
        else if (t->kind == TK_PIREP) {
            sb_s(&b, "P "); sb_i(&b, t->sev); sb_c(&b, ' ');
            if (t->has_pos) { sb_f(&b, t->lat, 2); sb_c(&b, ' '); sb_f(&b, t->lon, 2); } else sb_s(&b, "-");
        }
        sb_c(&b, '\n'); ds_s(s, line);
    }
    for (u32 i = 0; i < freport_n; i++) {
        freport_t *r = &freports[i];
        if (!r->used) continue;
        sb_init(&b, line, sizeof(line));
        sb_s(&b, "R "); sb_i(&b, r->pid); sb_c(&b, '/'); sb_i(&b, r->year); sb_c(&b, '/'); sb_i(&b, r->number);
        if (r->loc[0]) { sb_c(&b, '/'); sb_s(&b, r->loc); }
        sb_c(&b, ' '); sb_i(&b, r->nshapes); sb_c(&b, ' '); sb_i(&b, r->text ? (s64)slen(r->text) : 0);
        sb_c(&b, '\n'); ds_s(s, line);
    }
    int counts[8] = { 0 };
    double live[8] = { 0 }, keep = fisb_frame_ms;
    fview_build(live, 0); fview_valid = 0;
    for (u32 i = 0; i < fview_n; i++) counts[fblocks[fview[i]].gi]++;
    fisb_frame_ms = keep;
    { int nt = 0; double t[GRID_FRAMES + 1]; for (int g = 0; g < 8; g++) nt = MAX(nt, grid_times(g, t, GRID_FRAMES + 1)); sb_init(&b, line, sizeof(line)); sb_s(&b, "F "); sb_i(&b, nt); sb_s(&b, " "); sb_i(&b, (s64)fblock_n); sb_c(&b, '\n'); ds_s(s, line); }
    for (int g = 0; g < 8; g++) { sb_init(&b, line, sizeof(line)); sb_s(&b, "G "); sb_i(&b, grid_pids[g]); sb_c(&b, ' '); sb_i(&b, counts[g]); sb_c(&b, '\n'); ds_s(s, line); }
    for (int i = 0; i < MAX_FSTATIONS; i++) if (fstations[i].used) { sb_init(&b, line, sizeof(line)); sb_s(&b, "S "); sb_f(&b, fstations[i].lat, 4); sb_c(&b, ','); sb_f(&b, fstations[i].lon, 4); sb_c(&b, '\n'); ds_s(s, line); }
    if (!s->p) ds_c(s, 0);
    return s->p;
}

/* ---- time loop for the gridded layers --------------------------------------- */
/* The frames are the product times of the gridded layers switched on (times
 * within 90 s of each other are one frame), newest last; the newest is live. */
#define MAX_FRAMES 48
#define LOOP_FRAMES 16   /* the loop plays the newest 16; the replay can show any */
static const u32 grid_layer[8] = { FL_RADAR, FL_RADAR, FL_ICING, FL_ICING, FL_CLOUDS, FL_TURB, FL_TURB, FL_LIGHTNING };
static double ftimes[MAX_FRAMES];
static int ftimes_n, fplaying, fframe = -1;   /* fframe -1: live */
static double fplay_ms;
static int fisb_redraw;                        /* weather changed but not the map */
static int loop_first(void) { return ftimes_n > LOOP_FRAMES ? ftimes_n - LOOP_FRAMES : 0; }

static void frames_update(void) {
    double all[8 * (GRID_FRAMES + 1)], t[GRID_FRAMES + 1];
    int n = 0;
    for (int g = 0; g < 8; g++) {
        if (!(fisb_layers & grid_layer[g])) continue;
        int k = grid_times(g, t, GRID_FRAMES + 1);
        for (int i = 0; i < k; i++) all[n++] = t[i];
    }
    for (int i = 1; i < n; i++) { double v = all[i]; int j = i; while (j > 0 && all[j - 1] > v) { all[j] = all[j - 1]; j--; } all[j] = v; }
    double merged[8 * (GRID_FRAMES + 1)];
    int m = 0;
    for (int i = 0; i < n; i++) {
        if (m && all[i] - merged[m - 1] < 90000) merged[m - 1] = all[i];
        else merged[m++] = all[i];
    }
    int from = m > MAX_FRAMES ? m - MAX_FRAMES : 0;
    double shown = fframe >= 0 && fframe < ftimes_n ? ftimes[fframe] : 0;
    ftimes_n = m - from;
    for (int i = 0; i < ftimes_n; i++) ftimes[i] = merged[from + i];
    if (fframe >= 0) {   /* stay on the frame shown, or the nearest */
        int best = -1;
        for (int i = 0; i < ftimes_n; i++) if (ftimes[i] <= shown + 1) best = i;
        fframe = best < 0 ? 0 : best;
        if (fframe >= ftimes_n - 1 && !fplaying) fframe = -1;
    }
    if (ftimes_n < 2) { fframe = -1; fplaying = 0; }
}

static void frame_select(int i) {
    if (i >= ftimes_n - 1 || i < 0) i = -1;
    if (i == fframe) return;
    fframe = i;
    double t = i < 0 ? 0 : ftimes[i];
    if (t != fisb_frame_ms) { fisb_frame_ms = t; fview_valid = 0; fisb_redraw = 1; }
}

/* called every frame: advance the loop; newest frame held longer */
static void frames_tick(double t) {
    if (!fplaying || ftimes_n < 2) return;
    int at = fframe < 0 ? ftimes_n - 1 : fframe;
    if (t - fplay_ms < (at == ftimes_n - 1 ? 1500 : 600)) return;
    fplay_ms = t;
    frame_select(at == ftimes_n - 1 ? loop_first() : at < loop_first() ? loop_first() : at + 1);
}

static int grids_shown(void) { return fisb_on && (fisb_layers & (FL_RADAR | FL_LIGHTNING | FL_CLOUDS | FL_ICING | FL_TURB)) && ftimes_n >= 2; }

/* tooltip text for the hovered FIS-B item: the details, shortened */
static int fisb_tip(dstr_t *s) {
    if (!fhov_kind || (fsel == fhov_kind && (fhov_kind == FS_AIRPORT ? seq(fsel_id, fhov_id) : fsel_keys[0] == fhov_key))) return 0;
    int k = fsel, n = fsel_n; u32 key = fsel_keys[0]; char id[8];
    scpy(id, fsel_id, sizeof(id));
    fsel = fhov_kind; fsel_n = 1; fsel_keys[0] = fhov_key; scpy(fsel_id, fhov_id, sizeof(fsel_id));
    fd_compact = 1;
    int ok = fisb_details(s);
    fd_compact = 0;
    fsel = k; fsel_n = n; fsel_keys[0] = key; scpy(fsel_id, id, sizeof(fsel_id));
    return ok;
}
