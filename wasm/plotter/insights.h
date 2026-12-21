/* Interesting aircraft, the "Seen today" counts, the aggregator comparison and
 * the selected aircraft's flight profile.
 *
 * extras/seen.json, extras/compare.json and extras/range.json come from the
 * optional wasm1090-extras service (extras/); without it the page works from
 * what it holds itself. */

static float stats_y0, info_y1;   /* ui_extra.h, plotter.c */
static int stats_tab;

/* ---- interesting aircraft ------------------------------------------------------- */
enum { IN_MIL = 1, IN_FLAG = 2, IN_HELI = 4, IN_HIGH = 8, IN_FAST = 16, IN_RARE = 32, IN_FIRST = 64, IN_PIA = 128, IN_DIVERT = 256, IN_HOLD = 512, IN_TFR = 1024, IN_TFRNEAR = 2048, IN_GOAROUND = 4096, IN_OFFROUTE = 8192, IN_LOWFAR = 16384, IN_NEWTYPE = 32768, IN_LOITER = 65536 };
static double off_route_nm(const ac_t *a);   /* emergency.h */
static int low_far(const ac_t *a);
static int faa_tfr_state(const ac_t *a);   /* faa.h */
static int ga_recent(u32 addr);          /* airports.h */
static const char *swim_diverted(const ac_t *a);   /* swim.h */
static int interest_on = 1;   /* Options > Show aircraft */
#define SRV_IN 512
static u32 srv_in_addr[SRV_IN]; static u32 srv_in_bits[SRV_IN]; static int srv_in_n;   /* from extras/seen.json */

static u32 interest_bits(const ac_t *a) {
    u32 v = 0;
    if (a->military) v |= IN_MIL;
    if (a->db_flags & 2) v |= IN_FLAG;
    if (a->db_flags & 4) v |= IN_PIA;
    if (a->desc[0] == 'H') v |= IN_HELI;
    if (a->has_alt && !a->ground && a->alt >= 50000) v |= IN_HIGH;
    if (a->has_gs && a->gs >= 650) v |= IN_FAST;
    for (int i = 0; i < srv_in_n; i++) if (srv_in_addr[i] == a->addr) { v |= srv_in_bits[i]; break; }
    if (swim_diverted(a)) v |= IN_DIVERT;
    if (a->holding && !rp_on) v |= IN_HOLD;
    { int ts = faa_tfr_state(a); if (ts == 2) v |= IN_TFR; else if (ts == 1) v |= IN_TFRNEAR; }
    if (ga_recent(a->addr)) v |= IN_GOAROUND;
    if (off_route_nm(a) > 0) v |= IN_OFFROUTE;
    if (low_far(a)) v |= IN_LOWFAR;
    if (a->loiter_min && !a->holding && !rp_on) v |= IN_LOITER;
    return v;
}

static void interest_text(sb_t *b, u32 v) {
    static const char *nm[17] = { "military", "noted in the database", "helicopter", "very high", "very fast", "rare type here", "first time seen here", "privacy (PIA) address", "diverting", "holding or circling",
                                  "inside a TFR", "heading into a TFR", "went around", "off its filed route", "low, far from an airport",
                                  "first of its type here", "loitering in one area" };
    int any = 0;
    for (int i = 0; i < 17; i++) if (v & (1u << i)) { if (any) sb_s(b, ", "); sb_s(b, nm[i]); any = 1; }
}

/* a small gold star at the icon's top right (called by draw_aircraft) */
static void interest_mark(const ac_t *a, float x, float y) {
    if (!interest_on) return;
    u32 bits = interest_bits(a);
    if (!bits) return;
    /* rings: orange diverting, sky blue holding, red in or heading into a TFR, magenta went around,
     * yellow off its filed route or low far from an airport, green loitering */
    static const u32 ring_bit[6] = { IN_DIVERT, IN_HOLD, IN_TFR | IN_TFRNEAR, IN_GOAROUND, IN_OFFROUTE | IN_LOWFAR, IN_LOITER };
    static const u32 ring_col[6] = { RGB(255, 120, 0), RGB(40, 170, 255), RGB(225, 20, 20), RGB(220, 40, 200), RGB(240, 210, 0), RGB(60, 210, 110) };
    int nr = 0;
    for (int ring = 0; ring < 6; ring++) {
        if (!(bits & ring_bit[ring])) continue;
        float u = V.dpr, r = a->sr + (5 + nr++ * 4) * u, pts[64];
        for (int k = 0; k < 32; k++) { double s, c; sincos_(k * PI / 16, &s, &c); pts[2 * k] = x + r * (float)c; pts[2 * k + 1] = y + r * (float)s; }
        if (ring == 2 && !(bits & IN_TFR)) acc_dashed(&ACC, pts, 32, 2.2f * u, 5 * u, 3 * u);   /* dashed: not in it yet */
        else acc_stroke(&ACC, pts, 32, 1, 2.2f * u, 0);
        acc_fill(&ACC, FB, ring_col[ring], 1);
    }
    if (!(bits & ~(u32)(IN_DIVERT | IN_HOLD | IN_TFR | IN_TFRNEAR | IN_GOAROUND | IN_OFFROUTE | IN_LOWFAR | IN_LOITER))) return;
    float u = V.dpr, cx = x + a->sr * 0.8f + 2 * u, cy = y - a->sr * 0.8f - 2 * u, ro = 5.2f * u, ri = 2.2f * u;
    float pts[20];
    for (int k = 0; k < 10; k++) {
        double s, c; sincos_(-PI / 2 + k * PI / 5, &s, &c);
        float r = k & 1 ? ri : ro;
        pts[2 * k] = cx + r * (float)c; pts[2 * k + 1] = cy + r * (float)s;
    }
    acc_poly(&ACC, pts, 10); acc_fill(&ACC, FB, RGB(255, 196, 30), 1);
    acc_stroke(&ACC, pts, 10, 1, 0.9f * u, 0); acc_fill(&ACC, FB, RGB(90, 60, 0), 0.9f);
}

/* ---- seen today --------------------------------------------------------------------- */
static int seen_state;   /* 0 not asked, 1 asked, 2 have it, 3 not on the server */
static double seen_ms;
static char seen_day[16];
static int seen_total, seen_types_n, seen_ops_n, seen_int_n;
static char seen_type[10][8], seen_op[10][8]; static int seen_type_c[10], seen_op_c[10];
typedef struct { double t; char flight[10], type[8]; u32 why; } seen_int_t;
static seen_int_t seen_int[12];

static u32 why_bits(js_t *j) {
    u32 v = 0; int f = 1; char w[24];
    if (!js_eat(j, '[')) { js_skip(j); return 0; }
    while (js_elem(j, &f)) {
        if (js_str(j, w, sizeof(w)) < 0) { js_skip(j); continue; }
        if (seq(w, "military")) v |= IN_MIL; else if (seq(w, "interesting")) v |= IN_FLAG; else if (seq(w, "helicopter")) v |= IN_HELI;
        else if (seq(w, "high")) v |= IN_HIGH; else if (seq(w, "fast")) v |= IN_FAST; else if (seq(w, "rare")) v |= IN_RARE;
        else if (seq(w, "first")) v |= IN_FIRST; else if (seq(w, "pia")) v |= IN_PIA; else if (seq(w, "diverting")) v |= IN_DIVERT;
        else if (seq(w, "go-around")) v |= IN_GOAROUND; else if (seq(w, "new type")) v |= IN_NEWTYPE; else if (seq(w, "loitering")) v |= IN_LOITER;
    }
    return v;
}

static void seen_pairs(js_t *j, char (*name)[8], int *cnt, int *n) {
    int f = 1; *n = 0;
    if (!js_eat(j, '[')) { js_skip(j); return; }
    while (js_elem(j, &f)) {
        if (*n >= 10 || !js_eat(j, '[')) { js_skip(j); continue; }
        int g = 1, k = 0;
        while (js_elem(j, &g)) {
            if (k == 0) js_str_or_null(j, name[*n], 8);
            else if (k == 1 && js_peek(j) != 'n') cnt[*n] = (int)js_num(j);
            else js_skip(j);
            k++;
        }
        (*n)++;
    }
}

static void seen_loaded(const char *buf, u32 len) {
    js_t j; char key[16]; int f1 = 1;
    js_init(&j, buf, len);
    if (!js_eat(&j, '{')) return;
    srv_in_n = 0; seen_int_n = 0;
    while (js_member(&j, &f1, key, sizeof(key))) {
        if (seq(key, "day")) js_str_or_null(&j, seen_day, sizeof(seen_day));
        else if (seq(key, "aircraft") && js_peek(&j) != 'n') seen_total = (int)js_num(&j);
        else if (seq(key, "types")) seen_pairs(&j, seen_type, seen_type_c, &seen_types_n);
        else if (seq(key, "operators")) seen_pairs(&j, seen_op, seen_op_c, &seen_ops_n);
        else if (seq(key, "interesting") && js_eat(&j, '[')) {
            int f2 = 1;
            while (js_elem(&j, &f2)) {
                if (!js_eat(&j, '{')) { js_skip(&j); continue; }
                int f3 = 1; char hex[8] = ""; seen_int_t e; zero_bytes(&e, sizeof(e)); int live = 0;
                while (js_member(&j, &f3, key, sizeof(key))) {
                    if (seq(key, "hex")) js_str_or_null(&j, hex, sizeof(hex));
                    else if (seq(key, "flight")) js_str_or_null(&j, e.flight, sizeof(e.flight));
                    else if (seq(key, "type")) js_str_or_null(&j, e.type, sizeof(e.type));
                    else if (seq(key, "t") && js_peek(&j) != 'n') e.t = js_num(&j);
                    else if (seq(key, "live") && js_peek(&j) != 'n') live = js_peek(&j) == 't', js_skip(&j);
                    else if (seq(key, "why")) e.why = why_bits(&j);
                    else js_skip(&j);
                }
                trim_right(e.flight);
                if (seen_int_n < 12) seen_int[seen_int_n++] = e;
                u32 addr = 0;
                for (const char *p = hex; *p; p++) { int c = *p; addr = addr << 4 | (u32)(c <= '9' ? c - '0' : (c | 32) - 'a' + 10); }
                if (live && hex[0] && srv_in_n < SRV_IN) { srv_in_addr[srv_in_n] = addr; srv_in_bits[srv_in_n] = e.why & (IN_RARE | IN_FIRST | IN_NEWTYPE); srv_in_n++; }
            }
        } else js_skip(&j);
    }
    seen_state = 2;
}

/* the airline (ICAO) code of a callsign like "SWA1234" */
static int op_code(const char *flight, char *out) {
    if (!(flight[0] >= 'A' && flight[0] <= 'Z' && flight[1] >= 'A' && flight[1] <= 'Z' && flight[2] >= 'A' && flight[2] <= 'Z' && flight[3] >= '0' && flight[3] <= '9')) return 0;
    out[0] = flight[0]; out[1] = flight[1]; out[2] = flight[2]; out[3] = 0;
    return 1;
}

/* without the service: counts from what this page has seen (the replay store) */
static void seen_local(void) {
    static char tn[64][8], on[64][8]; static int tc[64], oc[64];
    int nt = 0, no = 0;
    seen_total = rp_nid;
    for (int i = 0; i < rp_nid; i++) {
        rp_id *r = &rp_ids[i];
        const ac_t *l = ac_find(r->addr);
        const char *type = l && l->type[0] ? l->type : r->type, *fl = l && l->flight[0] ? l->flight : r->flight;
        if (type[0]) {
            int k = 0; while (k < nt && !seq(tn[k], type)) k++;
            if (k == nt && nt < 64) { scpy(tn[nt], type, 8); tc[nt] = 0; nt++; }
            if (k < nt) tc[k]++;
        }
        char op[4];
        if (op_code(fl, op)) {
            int k = 0; while (k < no && !seq(on[k], op)) k++;
            if (k == no && no < 64) { scpy(on[no], op, 8); oc[no] = 0; no++; }
            if (k < no) oc[k]++;
        }
    }
    for (int pass = 0; pass < 2; pass++) {
        char (*nm)[8] = pass ? on : tn; int *c = pass ? oc : tc, n = pass ? no : nt;
        char (*dn)[8] = pass ? seen_op : seen_type; int *dc = pass ? seen_op_c : seen_type_c, *dnn = pass ? &seen_ops_n : &seen_types_n;
        *dnn = 0;
        for (int k = 0; k < 10; k++) {
            int best = -1;
            for (int m = 0; m < n; m++) if (c[m] > 0 && (best < 0 || c[m] > c[best])) best = m;
            if (best < 0) break;
            scpy(dn[k], nm[best], 8); dc[k] = c[best]; c[best] = -c[best]; (*dnn)++;
        }
        for (int m = 0; m < n; m++) if (c[m] < 0) c[m] = -c[m];
    }
    seen_int_n = 0;
    for (int i = 0; i < nac && seen_int_n < 12; i++) {
        const ac_t *a = &acs[i];
        u32 v = interest_bits(a);
        if (!v || now_ms - a->present_ms > 60000) continue;
        seen_int_t *e = &seen_int[seen_int_n++];
        e->t = json_now; scpy(e->flight, a->flight[0] ? a->flight : a->hex, sizeof(e->flight)); scpy(e->type, a->type, sizeof(e->type)); e->why = (u16)v;
    }
}

/* ---- aggregator comparison -------------------------------------------------------- */
typedef struct { u32 addr; char flight[10]; float lat, lon, alt, track, gs; } agg_t;
#define AGG_N 600
static agg_t *aggs;
static int agg_n, agg_state, agg_total, agg_here, agg_only;   /* agg_state 0 not asked, 1 asked, 2 have it, 3 not set up */
static double agg_t_unix, agg_ms, agg_radius;
static char agg_source[24];

static void compare_loaded(const char *buf, u32 len) {
    js_t j; char key[20]; int f1 = 1;
    js_init(&j, buf, len);
    if (!js_eat(&j, '{')) return;
    if (!aggs) aggs = xmalloc(AGG_N * sizeof(agg_t));
    if (!aggs) return;
    agg_n = 0;
    while (js_member(&j, &f1, key, sizeof(key))) {
        int c = js_peek(&j);
        if (seq(key, "source")) js_str_or_null(&j, agg_source, sizeof(agg_source));
        else if (seq(key, "t") && c != 'n') agg_t_unix = js_num(&j);
        else if (seq(key, "radius_nm") && c != 'n') agg_radius = js_num(&j);
        else if (seq(key, "aggregator") && c != 'n') agg_total = (int)js_num(&j);
        else if (seq(key, "here") && c != 'n') agg_here = (int)js_num(&j);
        else if (seq(key, "only_here") && c != 'n') agg_only = (int)js_num(&j);
        else if (seq(key, "missing") && js_eat(&j, '[')) {
            int f2 = 1;
            while (js_elem(&j, &f2)) {
                if (agg_n >= AGG_N || !js_eat(&j, '[')) { js_skip(&j); continue; }
                agg_t *g = &aggs[agg_n]; zero_bytes(g, sizeof(*g));
                int f3 = 1, k = 0; char hex[8] = "";
                while (js_elem(&j, &f3)) {   /* [hex, flight, lat, lon, alt, track, gs] */
                    int pc = js_peek(&j);
                    if (k == 0) js_str_or_null(&j, hex, sizeof(hex));
                    else if (k == 1) js_str_or_null(&j, g->flight, sizeof(g->flight));
                    else if (pc == 'n') { js_skip(&j); if (k == 4) g->alt = -2; else if (k == 5) g->track = -1; }
                    else { float v = (float)js_num(&j); if (k == 2) g->lat = v; else if (k == 3) g->lon = v; else if (k == 4) g->alt = v; else if (k == 5) g->track = v; else if (k == 6) g->gs = v; }
                    k++;
                }
                trim_right(g->flight);
                for (const char *p = hex; *p; p++) { int ch = *p; g->addr = g->addr << 4 | (u32)(ch <= '9' ? ch - '0' : (ch | 32) - 'a' + 10); }
                if (k >= 4) agg_n++;
            }
        } else js_skip(&j);
    }
    agg_state = 2;
}

/* aircraft the aggregator has and this receiver does not: grey outlines, moved on along their track */
static void draw_aggregator(double now) {
    if (!(map_layers & ML_AGG) || agg_state != 2 || rp_on) return;
    float u = V.dpr;
    int lab = labels_on(), f = font_pick(0, 10.5f * u);
    double age = json_now > 0 && agg_t_unix > 0 ? CLAMP(json_now - agg_t_unix, 0, 60) : 0;
    (void)now;
    for (int i = 0; i < agg_n; i++) {
        agg_t *g = &aggs[i];
        const ac_t *l = ac_find(g->addr);
        if (l && l->has_pos && now_ms - l->pos_ms < 30000) continue;   /* heard here meanwhile */
        double lat = g->lat, lon = g->lon;
        if (g->track >= 0 && g->gs > 30 && age > 0) {
            double nm = g->gs * age / 3600, s, c; sincos_(g->track * PI / 180, &s, &c);
            lat += nm * c / 60; lon += nm * s / (60 * MAX(0.01, cos_(lat * PI / 180)));
        }
        float x = (float)((merc_x(lon) - V.vx0) * V.scale), y = (float)((merc_y(lat) - V.vy0) * V.scale);
        if (x < -20 || y < -20 || x > V.W + 20 || y > V.H + 20) continue;
        double s, c; sincos_((g->track >= 0 ? g->track : 0) * PI / 180, &s, &c);
        float r = 7 * u, fx = (float)s, fy = (float)-c;
        float pts[8] = { x + fx * r, y + fy * r, x - fx * r * 0.7f + fy * r * 0.7f, y - fy * r * 0.7f - fx * r * 0.7f,
                         x - fx * r * 0.3f, y - fy * r * 0.3f, x - fx * r * 0.7f - fy * r * 0.7f, y - fy * r * 0.7f + fx * r * 0.7f };
        acc_stroke(&ACC, pts, 4, 1, 1.4f * u, 0);
        acc_fill(&ACC, FB, dark_map ? RGB(175, 180, 195) : RGB(105, 110, 125), 0.9f);
        if (lab && g->flight[0]) draw_text_halo(FB, V.W, V.H, f, x + r + 2 * u, y + 3 * u, g->flight, dark_map ? RGB(170, 175, 190) : RGB(100, 105, 120), HALO, 1.2f * u);
    }
}

/* ---- the selected aircraft's flight profile ---------------------------------------- */
static float pf_x0, pf_y0, pf_x1, pf_y1, pf_cx0, pf_cx1;
static double pf_t0, pf_t1;
static int pf_drag;
static float profile_y0;

static void draw_profile(void) {
    pf_x1 = 0; profile_y0 = V.H;
    if (!selected_addr || compact) return;
    rp_id *r = 0;
    for (int i = 0; i < rp_nid; i++) if (rp_ids[i].addr == selected_addr) { r = &rp_ids[i]; break; }
    if (!r || r->n < 3 || r->p[r->n - 1].t - r->p[0].t < 60) return;
    float u = V.dpr, pad = 10 * u, w = MIN(440 * u, V.W * 0.45f), h = 112 * u;
    float y1 = (show_stats && stats_y0 < V.H ? stats_y0 : V.H - 40 * u) - 8 * u, y0 = y1 - h;
    if (y0 < info_y1 + 8 * u) return;
    pf_x0 = pad; pf_x1 = pad + w; pf_y0 = y0; pf_y1 = y1; profile_y0 = y0;
    panel(pf_x0, pf_y0, pf_x1, pf_y1);
    int f = font_pick(0, 10.5f * u), fb = font_pick(1, 11.5f * u);
    pf_cx0 = pf_x0 + 42 * u; pf_cx1 = pf_x1 - 42 * u;
    float cy0 = pf_y0 + 22 * u, cy1 = pf_y1 - 18 * u;
    pf_t0 = r->p[0].t; pf_t1 = r->p[r->n - 1].t;
    float amax = 1000, smax = 100;
    static float spd[4096];
    u32 n = MIN(r->n, 4096), from = r->n - n;
    pf_t0 = r->p[from].t;
    for (u32 k = 0; k < n; k++) {
        const rp_pt *p = &r->p[from + k];
        amax = MAX(amax, p->alt);
        /* speed over about 30 s around the point */
        u32 a = k, b = k;
        while (a > 0 && p->t - r->p[from + a - 1].t <= 15) a--;
        while (b + 1 < n && r->p[from + b + 1].t - p->t <= 15) b++;
        const rp_pt *pa = &r->p[from + a], *pb = &r->p[from + b];
        float sp = -1;
        if (pb->t - pa->t >= 8) sp = (float)(gc_dist_nm(merc_lat(pa->my), merc_lon(pa->mx), merc_lat(pb->my), merc_lon(pb->mx)) / ((pb->t - pa->t) / 3600.0));
        spd[k] = sp < 900 ? sp : -1;
        if (spd[k] > smax) smax = spd[k];
    }
    amax = (float)(ceil_(amax / 5000) * 5000); smax = (float)(ceil_(smax / 100) * 100);
    double span = pf_t1 - pf_t0;
    fill_rect(FB, V.W, V.H, (int)pf_cx0, (int)cy0, (int)pf_cx1, (int)cy1, RGB(244, 246, 251), 1);
    for (int g = 1; g < 4; g++) { float gy = cy1 - (cy1 - cy0) * g / 4; fill_rect(FB, V.W, V.H, (int)pf_cx0, (int)gy, (int)pf_cx1, (int)gy + 1, RGB(222, 226, 236), 1); }
    /* speed, then altitude coloured as the trails */
    static float pts[2 * 4096];
    int m = 0;
    for (u32 k = 0; k < n; k++) {
        if (spd[k] < 0) continue;
        pts[2 * m] = pf_cx0 + (float)((r->p[from + k].t - pf_t0) / span) * (pf_cx1 - pf_cx0);
        pts[2 * m + 1] = cy1 - spd[k] / smax * (cy1 - cy0);
        m++;
    }
    if (m >= 2) { acc_stroke(&ACC, pts, m, 0, 1.2f * u, 0); acc_fill(&ACC, FB, RGB(120, 125, 145), 0.8f); }
    u32 cur = 0; int have = 0;
    float px = 0, py = 0;
    for (u32 k = 0; k < n; k++) {
        const rp_pt *p = &r->p[from + k];
        float x = pf_cx0 + (float)((p->t - pf_t0) / span) * (pf_cx1 - pf_cx0), y = cy1 - MAX(p->alt, 0) / amax * (cy1 - cy0);
        if (p->alt == -2) { have = 0; continue; }
        if (k && have) {
            u32 c = alt_color(p->alt);
            if (c != cur && cur) acc_fill(&ACC, FB, cur, 1);
            cur = c;
            acc_segment(&ACC, px, py, x, y, 1.1f * u);
        }
        px = x; py = y; have = 1;
    }
    if (cur) acc_fill(&ACC, FB, cur, 1);
    char t[64]; sb_t b;
    sb_init(&b, t, sizeof(t)); sb_s(&b, "Flight profile");
    const ac_t *a = ac_find(selected_addr);
    if (a && (a->flight[0] || a->reg[0])) { sb_s(&b, "  "); sb_s(&b, a->flight[0] ? a->flight : a->reg); }
    draw_text(FB, V.W, V.H, fb, pf_x0 + pad, pf_y0 + 15 * u, t, RGB(25, 35, 70), 1);
    float kx = pf_x1 - pad - text_width(f, "altitude  speed");
    draw_text(FB, V.W, V.H, f, kx, pf_y0 + 15 * u, "altitude", alt_color(20000), 1);
    draw_text(FB, V.W, V.H, f, kx + text_width(f, "altitude  "), pf_y0 + 15 * u, "speed", RGB(120, 125, 145), 1);
    sb_init(&b, t, sizeof(t)); fmt_altv(&b, amax);
    draw_text(FB, V.W, V.H, f, pf_x0 + 4 * u, cy0 + 8 * u, t, RGB(60, 65, 85), 1);
    draw_text(FB, V.W, V.H, f, pf_x0 + 4 * u, cy0 + 20 * u, alt_unit(), RGB(60, 65, 85), 1);
    sb_init(&b, t, sizeof(t)); fmt_spd(&b, smax);
    draw_text(FB, V.W, V.H, f, pf_cx1 + 4 * u, cy0 + 8 * u, t, RGB(110, 115, 135), 1);
    draw_text(FB, V.W, V.H, f, pf_cx1 + 4 * u, cy0 + 20 * u, spd_unit(), RGB(110, 115, 135), 1);
    sb_init(&b, t, sizeof(t)); fmt_utc(&b, (rp_base + pf_t0) * 1000, 0);
    draw_text(FB, V.W, V.H, f, pf_cx0, pf_y1 - 5 * u, t, RGB(60, 65, 85), 1);
    sb_init(&b, t, sizeof(t)); fmt_utc(&b, (rp_base + pf_t1) * 1000, 0);
    draw_text(FB, V.W, V.H, f, pf_cx1 - text_width(f, t), pf_y1 - 5 * u, t, RGB(60, 65, 85), 1);
    const char *hint = rp_on ? "click or drag to move the replay" : "click to replay from there";
    draw_text(FB, V.W, V.H, f, (pf_cx0 + pf_cx1 - text_width(f, hint)) / 2, pf_y1 - 5 * u, hint, RGB(130, 135, 150), 1);
    if (rp_on) {   /* the replay time */
        double tt = rp_t - rp_base;
        if (tt >= pf_t0 && tt <= pf_t1) {
            float x = pf_cx0 + (float)((tt - pf_t0) / span) * (pf_cx1 - pf_cx0);
            fill_rect(FB, V.W, V.H, (int)(x - u), (int)cy0, (int)(x + u), (int)cy1, RGB(200, 40, 40), 1);
        }
    }
}
static int profile_inside(float x, float y) { return pf_x1 > 0 && x >= pf_x0 && x < pf_x1 && y >= pf_y0 && y < pf_y1; }
static void profile_seek(float x) {
    float k = CLAMP((x - pf_cx0) / (pf_cx1 - pf_cx0), 0, 1);
    double t = rp_base + pf_t0 + (pf_t1 - pf_t0) * k;
    if (!rp_on) { rp_on = 1; rp_playing = 0; rp_tick_ms = now_ms; }
    rp_t = t;
}
