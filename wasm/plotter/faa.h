/* FAA airport delays and temporary flight restrictions from the
 * wasm1090-extras service (extras/faa.py), as extras/faa.json:
 *
 *   {"t": <unix s>,
 *    "delays": [[airport, kind, text], ...],      kind S ground stop, G ground
 *              delay program, D departure delays, A arrival delays, C closed,
 *              N closed to some traffic
 *    "tfrs": [[id, type, name, from, to, floor_ft, ceiling_ft, ceiling_agl, text,
 *              [lat, lon, lat, lon, ...]], ...]}   one row per shape
 *
 * Delays go under the airport on the Airports board and as a badge on the map
 * (not N, which is usually "closed to transient GA"). TFRs in force are drawn
 * red, those starting within 24 hours dashed orange; an aircraft inside one in
 * force, within its altitudes, or heading into one within 2 minutes, gets a
 * red ring and a note in its details. A ceiling given above the ground is
 * taken from the elevation of the nearest airport within 30 nm of the TFR.
 * Without the service the file is a 404 and nothing is drawn. */

typedef struct { int ap; char id[8]; u8 kind; char text[200]; } fdl_t;
#define FDL_N 96
static fdl_t fdl[FDL_N];
static int fdl_n, fdl_resolved;
typedef struct {
    char id[12], type[24], name[96], text[1520];
    double from, to; s32 lo, hi; u8 agl; s16 gnd; u8 gnd_set;
    u32 p0, np; float bx0, by0, bx1, by1;   /* mercator */
} tfr_t;
#define TFR_N 160
#define TFR_PTS 40000
static tfr_t tfrs[TFR_N];
static int tfr_n;
static float *tfr_xy;   /* TFR_PTS points, from the heap on the first load */
static u32 tfr_used;
static int faa_state;   /* 0 not asked, 1 asked, 2 have it, 3 none */
static double faa_ms;

static void faa_loaded(const char *buf, u32 len) {
    js_t j; char key[16]; int f1 = 1;
    js_init(&j, buf, len);
    if (!js_eat(&j, '{')) { faa_state = 3; return; }
    if (!tfr_xy) tfr_xy = xmalloc(TFR_PTS * 2 * sizeof(float));
    fdl_n = 0; tfr_n = 0; tfr_used = 0; fdl_resolved = 0;
    while (js_member(&j, &f1, key, sizeof(key))) {
        int delays = seq(key, "delays"), tf = seq(key, "tfrs");
        if ((!delays && !tf) || !js_eat(&j, '[')) { js_skip(&j); continue; }
        int f2 = 1;
        while (js_elem(&j, &f2)) {
            if (!js_eat(&j, '[')) { js_skip(&j); continue; }
            int f3 = 1, idx = 0;
            if (delays) {
                fdl_t d; zero_bytes(&d, sizeof(d)); d.ap = -1;
                char k[4] = "";
                while (js_elem(&j, &f3)) {
                    if (js_peek(&j) != '"') js_skip(&j);
                    else if (idx == 0) js_str(&j, d.id, sizeof(d.id));
                    else if (idx == 1) js_str(&j, k, sizeof(k));
                    else if (idx == 2) js_str(&j, d.text, sizeof(d.text));
                    else js_skip(&j);
                    idx++;
                }
                d.kind = (u8)k[0];
                if (d.id[0] && d.kind && fdl_n < FDL_N) fdl[fdl_n++] = d;
                continue;
            }
            tfr_t *t = tfr_n < TFR_N && tfr_xy ? &tfrs[tfr_n] : 0;
            if (t) { zero_bytes(t, sizeof(*t)); t->p0 = tfr_used; t->bx0 = t->by0 = 1e9f; t->bx1 = t->by1 = -1e9f; }
            while (js_elem(&j, &f3)) {
                int c = js_peek(&j);
                if (!t || c == 'n') js_skip(&j);
                else if (idx == 0 && c == '"') js_str(&j, t->id, sizeof(t->id));
                else if (idx == 1 && c == '"') js_str(&j, t->type, sizeof(t->type));
                else if (idx == 2 && c == '"') js_str(&j, t->name, sizeof(t->name));
                else if (idx == 3 && c != '"') t->from = js_num(&j);
                else if (idx == 4 && c != '"') t->to = js_num(&j);
                else if (idx == 5 && c != '"') t->lo = (s32)js_num(&j);
                else if (idx == 6 && c != '"') t->hi = (s32)js_num(&j);
                else if (idx == 7 && c != '"') t->agl = (u8)js_num(&j);
                else if (idx == 8 && c == '"') js_str(&j, t->text, sizeof(t->text));
                else if (idx == 9 && js_eat(&j, '[')) {
                    int f4 = 1, m = 0; double la = 0;
                    while (js_elem(&j, &f4)) {
                        if (js_peek(&j) == '"' || js_peek(&j) == 'n') { js_skip(&j); continue; }
                        double v = js_num(&j);
                        if (!(m++ & 1)) { la = v; continue; }
                        if (tfr_used >= TFR_PTS) continue;
                        float x = (float)merc_x(v), y = (float)merc_y(la);
                        tfr_xy[2 * tfr_used] = x; tfr_xy[2 * tfr_used + 1] = y; tfr_used++; t->np++;
                        t->bx0 = MIN(t->bx0, x); t->bx1 = MAX(t->bx1, x); t->by0 = MIN(t->by0, y); t->by1 = MAX(t->by1, y);
                    }
                } else js_skip(&j);
                idx++;
            }
            if (t && t->np >= 3) tfr_n++;
            else if (t) tfr_used = t->p0;
        }
    }
    faa_state = 2;
}

/* airports for the delays and the ground under the TFRs, once aero.bin has loaded */
static void faa_resolve(void) {
    if (fdl_resolved || aero_state != 2 || !nairport) return;
    fdl_resolved = 1;
    for (int i = 0; i < fdl_n; i++) fdl[i].ap = airport_by_id(fdl[i].id);
    for (int i = 0; i < tfr_n; i++) {
        tfr_t *t = &tfrs[i];
        if (!t->agl || t->gnd_set) continue;
        double lat = merc_lat((t->by0 + t->by1) / 2), lon = merc_lon((t->bx0 + t->bx1) / 2), best = 30;
        for (u32 k = 0; k < nairport; k++) {
            const airport_t *a = &airports[k];
            if (fabs_(a->lat - lat) > 0.6) continue;
            double d = gc_dist_nm(lat, lon, a->lat, a->lon);
            if (d < best) { best = d; t->gnd = a->elev; }
        }
        t->gnd_set = 1;
    }
}

/* 2 in force, 1 starting within 24 hours, 0 neither */
static int tfr_when(const tfr_t *t, double now) {
    if (now <= 0) return 0;
    if ((t->from <= 0 || t->from <= now) && (t->to <= 0 || t->to > now)) return 2;
    return t->from > now && t->from - now < 86400 ? 1 : 0;
}

static int tfr_inside_xy(const tfr_t *t, float x, float y) {
    if (x < t->bx0 || x > t->bx1 || y < t->by0 || y > t->by1) return 0;
    const float *p = tfr_xy + 2 * t->p0;
    int in = 0;
    for (u32 i = 0, k = t->np - 1; i < t->np; k = i++) {
        float xi = p[2 * i], yi = p[2 * i + 1], xk = p[2 * k], yk = p[2 * k + 1];
        if ((yi > y) != (yk > y) && x < (xk - xi) * (y - yi) / (yk - yi) + xi) in = !in;
    }
    return in;
}

/* is the aircraft inside a TFR in force, within its altitudes (2), or heading into one within 2 minutes (1)? */
static const tfr_t *tfr_hit;
static int faa_tfr_state(const ac_t *a) {
    tfr_hit = 0;
    if (!tfr_n || !a->has_pos || !a->has_alt || a->ground || rp_on) return 0;
    double now = json_now;
    float x = (float)merc_x(a->lon), y = (float)merc_y(a->lat), x2 = x, y2 = y;
    if (a->has_track && a->has_gs && a->gs > 30) {
        double d = a->gs * 120 / 3600.0, s, c; sincos_(a->track * PI / 180, &s, &c);
        double lat2 = a->lat + d * c / 60, lon2 = a->lon + d * s / 60 / MAX(0.2, cos_(a->lat * PI / 180));
        x2 = (float)merc_x(lon2); y2 = (float)merc_y(lat2);
    }
    int best = 0;
    for (int i = 0; i < tfr_n; i++) {
        const tfr_t *t = &tfrs[i];
        if (tfr_when(t, now) != 2) continue;
        float top = (float)t->hi + (t->agl ? t->gnd : 0);
        if (t->hi > 0 && (a->alt > top || a->alt < t->lo)) continue;
        if (tfr_inside_xy(t, x, y)) { tfr_hit = t; return 2; }
        if (!best && tfr_inside_xy(t, x2, y2)) { best = 1; tfr_hit = t; }
    }
    return best;
}

static void tfr_alts(sb_t *b, const tfr_t *t) {
    if (t->lo <= 0) sb_s(b, "surface"); else { sb_thou(b, t->lo); sb_s(b, " ft"); }
    sb_s(b, " to ");
    if (t->hi <= 0) sb_s(b, "?"); else { sb_thou(b, t->hi); sb_s(b, t->agl ? " ft above the ground" : " ft"); }
}

/* the map: TFRs and delay badges (called from render_overlay, under the aircraft) */
static int faa_on(void) { return (map_layers & ML_TFR) && faa_state == 2; }
static void faa_draw(void) {
    if (!faa_on()) return;
    faa_resolve();
    float u = V.dpr;
    double now = rp_on ? rp_t : json_now, vx1 = V.vx0 + V.W / V.scale, vy1 = V.vy0 + V.H / V.scale;
    static float pts[2 * 2048];
    int f = font_pick(1, 10.5f * u);
    for (int i = 0; i < tfr_n; i++) {
        const tfr_t *t = &tfrs[i];
        int w = tfr_when(t, now);
        if (!w || t->bx1 < V.vx0 || t->bx0 > vx1 || t->by1 < V.vy0 || t->by0 > vy1) continue;
        int n = MIN((int)t->np, 2048);
        float lx = 0, ly = 1e9f;
        for (int k = 0; k < n; k++) {
            pts[2 * k] = (float)((tfr_xy[2 * (t->p0 + k)] - V.vx0) * V.scale);
            pts[2 * k + 1] = (float)((tfr_xy[2 * (t->p0 + k) + 1] - V.vy0) * V.scale);
            if (pts[2 * k + 1] < ly) { ly = pts[2 * k + 1]; lx = pts[2 * k]; }
        }
        if (w == 2) {
            acc_poly(&ACC, pts, n); acc_fill(&ACC, FB, RGB(230, 30, 30), 0.13f);
            acc_stroke(&ACC, pts, n, 1, 1.8f * u, 0); acc_fill(&ACC, FB, RGB(210, 20, 20), 0.9f);
        } else {
            acc_dashed(&ACC, pts, n, 1.5f * u, 6 * u, 4 * u); acc_fill(&ACC, FB, RGB(235, 130, 0), 0.9f);
        }
        float bw = (float)((t->bx1 - t->bx0) * V.scale);
        if (V.z >= 6.5 && bw > 40 * u) {   /* "TFR VIP" at the top of the shape */
            char s[48]; sb_t b; sb_init(&b, s, sizeof(s));
            sb_s(&b, w == 2 ? "TFR " : "TFR soon: "); sb_s(&b, t->type);
            float tw = text_width(f, s);
            draw_text_halo(FB, V.W, V.H, f, lx - tw / 2, ly - 4 * u, s, w == 2 ? RGB(190, 20, 20) : RGB(190, 100, 0), RGB(255, 255, 255), 1.3f * u);
        }
    }
    if (V.z < 5 || rp_on) return;
    int fl = font_pick(1, 9.5f * u);
    for (int i = 0; i < fdl_n; i++) {
        const fdl_t *d = &fdl[i];
        if (d->ap < 0 || d->kind == 'N') continue;
        int dup = 0; for (int k = 0; k < i; k++) if (fdl[k].ap == d->ap && fdl[k].kind != 'N') dup = 1;
        if (dup) continue;
        const airport_t *a = &airports[d->ap];
        float x = (float)((merc_x(a->lon) - V.vx0) * V.scale), y = (float)((merc_y(a->lat) - V.vy0) * V.scale);
        if (x < -20 || y < -20 || x > V.W + 20 || y > V.H + 20) continue;
        int red = 0; for (int k = 0; k < fdl_n; k++) if (fdl[k].ap == d->ap && (fdl[k].kind == 'S' || fdl[k].kind == 'C')) red = 1;
        u32 col = red ? RGB(210, 25, 25) : RGB(225, 140, 0);
        float bx = x + 9 * u, by = y - 9 * u;
        acc_disc(&ACC, bx, by, 6 * u, 16); acc_fill(&ACC, FB, RGB(255, 255, 255), 1);
        acc_disc(&ACC, bx, by, 5 * u, 16); acc_fill(&ACC, FB, col, 1);
        draw_text(FB, V.W, V.H, fl, bx - text_width(fl, "!") / 2, by + fonts[fl].ascent / 2.0f - u, "!", RGB(255, 255, 255), 1);
        if (V.z >= 7) {
            const char *lab = "DELAYS";
            for (int k = 0; k < fdl_n; k++) if (fdl[k].ap == d->ap) { if (fdl[k].kind == 'S') lab = "GROUND STOP"; else if (fdl[k].kind == 'C' && lab[0] != 'G') lab = "CLOSED"; else if (fdl[k].kind == 'G' && lab[0] == 'D') lab = "GROUND DELAY"; }
            draw_text_halo(FB, V.W, V.H, fl, bx + 8 * u, by + fonts[fl].ascent / 2.0f - u, lab, col, RGB(255, 255, 255), 1.3f * u);
        }
    }
}

/* what is under a point of the map: 1 a delay badge (idx: airport), 2 a TFR (idx: index), 0 nothing */
static int faa_hit(double px, double py, int *idx) {
    if (!faa_on() || px < 0) return 0;
    float u = V.dpr;
    if (V.z >= 5 && !rp_on)
        for (int i = 0; i < fdl_n; i++) {
            const fdl_t *d = &fdl[i];
            if (d->ap < 0 || d->kind == 'N') continue;
            const airport_t *a = &airports[d->ap];
            float x = (float)((merc_x(a->lon) - V.vx0) * V.scale) + 9 * u, y = (float)((merc_y(a->lat) - V.vy0) * V.scale) - 9 * u;
            if (fabs_(px - x) <= 8 * u && fabs_(py - y) <= 8 * u) { *idx = d->ap; return 1; }
        }
    double now = rp_on ? rp_t : json_now;
    float mx = (float)(V.vx0 + px / V.scale), my = (float)(V.vy0 + py / V.scale);
    for (int i = 0; i < tfr_n; i++)
        if (tfr_when(&tfrs[i], now) && tfr_inside_xy(&tfrs[i], mx, my)) { *idx = i; return 2; }
    return 0;
}

/* the details of a badge or a TFR, for the tooltip and the panel a click opens */
static int faa_text(dstr_t *s, int kind, int idx) {
    char line[200]; sb_t b;
    if (kind == 1) {
        const airport_t *a = &airports[idx];
        sb_init(&b, line, sizeof(line)); sb_s(&b, a->id); sb_s(&b, "  "); sb_s(&b, a->name);
        ds_line(s, line, "");
        s->n--; s->p[s->n] = 0;
        for (int k = 0; k < fdl_n; k++) if (fdl[k].ap == idx) ds_line(s, 0, fdl[k].text);
        ds_line(s, 0, "FAA airport status");
        return 1;
    }
    if (kind != 2 || idx >= tfr_n) return 0;
    const tfr_t *t = &tfrs[idx];
    int w = tfr_when(t, rp_on ? rp_t : json_now);
    sb_init(&b, line, sizeof(line)); sb_s(&b, "TFR "); sb_s(&b, t->id); sb_s(&b, "  "); sb_s(&b, t->type);
    ds_line(s, line, t->name);
    sb_init(&b, line, sizeof(line)); tfr_alts(&b, t); ds_line(s, 0, line);
    sb_init(&b, line, sizeof(line));
    if (t->from > 0) { sb_s(&b, w == 2 ? "Since " : "From "); fmt_utc(&b, t->from * 1000, 1); }
    if (t->to > 0) { sb_s(&b, b.n ? " until " : "Until "); fmt_utc(&b, t->to * 1000, 1); }
    if (!b.n) sb_s(&b, "Until further notice");
    ds_line(s, 0, line);
    if (t->text[0]) ds_line(s, 0, t->text);
    return 1;
}

/* the hover tooltip over a delay badge or a TFR (not the one whose details are open) */
static int faa_sel, faa_sel_idx;   /* clicked: kind as faa_hit, and which */
static int faa_tip(dstr_t *s) {
    int idx, k = faa_hit(cursor_x, cursor_y, &idx);
    if (!k || (k == faa_sel && idx == faa_sel_idx)) return 0;
    return faa_text(s, k, idx);
}

/* a click on the map: open the details of what is under it */
static int faa_click(double x, double y) {
    faa_sel = faa_hit(x, y, &faa_sel_idx);
    return faa_sel;
}

/* the board: the airport's delays, one line each, under its heading */
static int faa_delays_at(u32 ai) {
    if (faa_state != 2 || rp_on) return 0;
    faa_resolve();
    int n = 0;
    for (int i = 0; i < fdl_n; i++) n += fdl[i].ap == (int)ai;
    return MIN(n, 4);
}
static float faa_draw_delays(u32 ai, float x, float y, float w) {
    if (!faa_delays_at(ai)) return y;
    float u = V.dpr; int fs = font_pick(0, 11 * u), fb = font_pick(1, 11 * u), shown = 0;
    for (int i = 0; i < fdl_n && shown < 4; i++) {
        const fdl_t *d = &fdl[i];
        if (d->ap != (int)ai) continue;
        shown++;
        if (y + 14 * u > bd_y0 && y < bd_y1) {
            u32 col = d->kind == 'S' || d->kind == 'C' ? RGB(190, 25, 25) : d->kind == 'N' ? RGB(110, 115, 130) : RGB(175, 105, 0);
            char t[200]; scpy(t, d->text, sizeof(t));
            u32 len = slen(t);
            while (len > 3 && text_width(d->kind == 'N' ? fs : fb, t) > w) { len--; t[len] = 0; t[len - 1] = t[len - 2] = t[len - 3] = '.'; }
            draw_text(FB, V.W, V.H, d->kind == 'N' ? fs : fb, x, y + 11 * u, t, col, 1);
        }
        y += 14 * u;
    }
    return y;
}
