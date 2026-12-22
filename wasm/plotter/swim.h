/* FAA SWIM data from the wasm1090-extras service (extras/README.md), as
 * extras/flights.json:
 *
 *   {"t": <unix s>, "src": "FAA SWIM",
 *    "flights": [[callsign, hex, type, from, to, dep_t, dep_actual, arr_t, arr_actual, dep_rwy, arr_rwy, diverted_from], ...],
 *    "events":  [[airport, "A" or "D", callsign, hex, type, runway, t, other_airport, source], ...],
 *    "airports": [[airport, ATIS letters, ATIS time, ATIS text, low runway visual ranges "17R 1800"], ...],
 *    "cleared": [[airport, callsign, type, destination, clearance time, gate, departure procedure], ...]}
 *
 * Flights are the FAA's flight plans (SFDPS), and are the authority for the
 * route shown (origin - destination) ahead of the route API. Events are
 * arrivals and departures the FAA reported (tower departure events, surface
 * movement, actual times in flight plans); they go on the Airports board,
 * merged with the ones found in the positions, and their runway wins. A
 * flight whose destination changed in the air (diverted_from is its first
 * destination) gets an orange ring and "diverted from" in its route.
 * Flights in the air whose plan ends at an airport are its "Arriving next"
 * list on the board, by the FAA's estimated time; the ATIS and any runway
 * visual range below 6,000 ft go under the airport's heading. Aircraft the
 * tower has cleared to depart (tower departure events) that have not taken
 * off yet are its "Departing next" list.
 * Without the service the file is a 404 and nothing changes. */

typedef struct { char cs[9], type[6], from[5], to[5], div[5], route[40]; u32 hex; double arr_t, edct; float off; u8 used, dep_act, arr_act; int fa, ta; } swf_t;   /* edct: TFMS controlled departure time, 0 if none */   /* fa, ta: airports, or -1 */
#define SWF_N 8192
static swf_t swf[SWF_N];
static int swf_count, swim_state;   /* swim_state: 0 not asked, 1 asked, 2 have it, 3 none */
static double swim_ms, swim_t;
typedef struct { u16 ap; char code[8], rvr[48], text[620], cfg[72]; double t; } swa_t;   /* cfg: TFMS runways in use and rates */   /* an airport's ATIS and runway visual range */
#define SWA_N 48
static swa_t swa[SWA_N];
static int swa_n;
static int swim_early;   /* loaded before the airports were: load again once they are */
typedef struct { u16 ap; char cs[9], type[6], to[5], gate[8], sid[10]; double t; } swc_t;   /* cleared to depart */
#define SWC_N 96
static swc_t swc[SWC_N];
static int swc_n;

static u32 swf_hash(const char *cs) { u32 h = 2166136261u; for (; *cs; cs++) h = (h ^ (u8)*cs) * 16777619u; return h; }
static swf_t *swf_find(const char *cs, int create) {
    if (!cs[0]) return 0;
    u32 h = swf_hash(cs);
    for (u32 k = 0; k < SWF_N / 2; k++) {
        swf_t *f = &swf[(h + k) & (SWF_N - 1)];
        if (!f->used) { if (!create) return 0; zero_bytes(f, sizeof(*f)); scpy(f->cs, cs, sizeof(f->cs)); f->used = 1; swf_count++; return f; }
        if (seq(f->cs, cs)) return f;
    }
    return 0;
}

/* the route from the FAA flight plan, "KOKC - KDEN" (routes.h asks this first) */
/* is a route's airport code this airport: "KOKC", or "OKC" for KOKC */
static int same_ap(const char *code, u32 n, const char *id) {
    u32 k = 0; while (id[k]) k++;
    const char *x = id;
    if (n == 3 && k == 4 && id[0] == 'K') { x = id + 1; k = 3; }
    if (n != k) return 0;
    for (u32 i = 0; i < n; i++) if (up_c(code[i]) != up_c(x[i])) return 0;
    return 1;
}
/* is a arriving at (LA_ARR) or departing from (LA_DEP) airport id: by its FAA flight plan,
 * else by the route lookup ("KDFW - KFSD - KMSP": a stop in between is both) */
static int ac_airport_dir(const ac_t *a, const char *id) {
    if (!a->flight[0]) return 0;
    const swf_t *f = swf_count ? swf_find(a->flight, 0) : 0;
    if (f && (f->from[0] || f->to[0]))
        return (same_ap(f->to, slen(f->to), id) ? LA_ARR : 0) | (same_ap(f->from, slen(f->from), id) ? LA_DEP : 0);
    const char *r = route_of(a);
    int bits = 0, i = 0, first = 1;
    while (r[i] && r[i] != '(') {
        while (r[i] == ' ' || r[i] == '-') i++;
        int s = i;
        while (r[i] && r[i] != ' ' && r[i] != '-' && r[i] != '(') i++;
        if (i == s) break;
        int j = i; while (r[j] == ' ' || r[j] == '-') j++;
        int last = !r[j] || r[j] == '(';
        if (same_ap(r + s, (u32)(i - s), id)) bits |= first ? LA_DEP : last ? LA_ARR : LA_ARR | LA_DEP;
        first = 0;
    }
    return bits;
}

/* the TFMS controlled departure time (EDCT) of a flight not yet departed; 0 if none */
static double swim_edct(const char *cs) {
    const swf_t *f = swf_count && cs[0] ? swf_find(cs, 0) : 0;
    return f && !f->dep_act ? f->edct : 0;
}

static const char *swim_route(const char *cs) {
    const swf_t *f = swf_count ? swf_find(cs, 0) : 0;
    return f && f->route[0] ? f->route : "";
}

/* diverting: the FAA gave this flight a new destination while it was in the air */
static const char *swim_diverted(const ac_t *a) {
    const swf_t *f = swf_count && a->flight[0] ? swf_find(a->flight, 0) : 0;
    return f && f->div[0] ? f->div : 0;
}

/* the runway end at an airport by its name ("17C", or "17C/35C" from surface movement) */
static int swim_runway(u32 ai, const char *name, u16 *rwy, u8 *end) {
    const airport_t *a = &airports[ai];
    char n[6]; int m = 0;
    while (name[m] && name[m] != '/' && m < 5) { n[m] = name[m]; m++; }
    n[m] = 0;
    if (!n[0]) return 0;
    char alt[6]; sb_t b; sb_init(&b, alt, sizeof(alt));   /* "9" and "09" are the same runway */
    if (n[0] == '0') sb_s(&b, n + 1); else { sb_c(&b, '0'); sb_s(&b, n); }
    for (u32 w = 0; w < a->nr; w++) {
        const rwy_t *r = &rwys[ap_rwys[a->r0 + w]];
        for (int e = 0; e < 2; e++) {
            const char *id = e ? r->e2 : r->e1;
            if (seq(id, n) || seq(id, alt)) { *rwy = (u16)ap_rwys[a->r0 + w]; *end = (u8)e; return 1; }
        }
    }
    return 0;
}

/* an FAA-reported arrival or departure: merged with one found in the positions
 * (same aircraft, airport and kind within 15 minutes), else added */
static void swim_event(u32 ai, int kind, const char *cs, u32 hex, const char *type, const char *rwy_name, double t) {
    u16 rwy = 0xffff; u8 end = 0;
    int have_rwy = rwy_name[0] && swim_runway(ai, rwy_name, &rwy, &end);
    for (int i = 0; i < apev_n; i++) {
        apev_t *e = &apevs[i];
        if (e->ap != ai || e->kind != kind || fabs_(e->t - t) > 900) continue;
        if (!((hex && e->addr == hex) || (cs[0] && seq(e->flight, cs)))) continue;
        if (!e->src) e->t = t;                     /* the FAA's time over the one estimated here */
        if (have_rwy) { e->rwy = rwy; e->end = end; }
        if (!e->addr && hex) e->addr = hex;
        if (!e->type[0] && type[0]) scpy(e->type, type, sizeof(e->type));
        e->src = 1;
        return;
    }
    /* one the page found at another airport for the same aircraft is a wrong guess: hide it */
    for (int i = 0; i < apev_n; i++) {
        apev_t *g = &apevs[i];
        if (!g->src && g->ap != ai && g->kind == kind && fabs_(g->t - t) < 900 && ((hex && g->addr == hex) || (cs[0] && seq(g->flight, cs)))) g->t = -1e18;
    }
    apev_t *e = &apevs[apev_head];
    zero_bytes(e, sizeof(*e));
    e->addr = hex; scpy(e->flight, cs[0] ? cs : "?", sizeof(e->flight)); scpy(e->type, type, sizeof(e->type));
    e->ap = (u16)ai; e->rwy = rwy; e->end = end; e->kind = (u8)kind; e->t = t; e->src = 1;
    apev_head = (apev_head + 1) % APEV_N;
    if (apev_n < APEV_N) apev_n++;
}

/* is this airport one the board covers (within about 300 nm of the receiver, or any when its position is not known)? */
static int swim_near(int ai) {
    if (ai < 0 || !ap_ready) return 0;
    if (!have_rx) return 1;
    const airport_t *a = &airports[ai];
    return fabs_(a->lat - rx_lat) <= 5.2 && fabs_(a->lon - rx_lon) <= 5.2 / MAX(0.2, cos_(rx_lat * PI / 180));
}

static void swim_loaded(const char *buf, u32 len) {
    js_t j; char key[16]; int f1 = 1;
    js_init(&j, buf, len);
    if (!js_eat(&j, '{')) { swim_state = 3; return; }
    zero_bytes(swf, sizeof(swf)); swf_count = 0; swa_n = 0; swc_n = 0;
    while (js_member(&j, &f1, key, sizeof(key))) {
        if (seq(key, "t") && js_peek(&j) != 'n') { swim_t = js_num(&j); continue; }
        int flights = seq(key, "flights"), events = seq(key, "events");
        if (seq(key, "cleared") && js_eat(&j, '[')) {
            int fa = 1;
            while (js_elem(&j, &fa)) {
                if (!js_eat(&j, '[')) { js_skip(&j); continue; }
                char id[8] = ""; swc_t c; zero_bytes(&c, sizeof(c));
                int f3 = 1, idx = 0;
                while (js_elem(&j, &f3)) {
                    int ch = js_peek(&j);
                    if (ch == 'n') js_skip(&j);
                    else if (idx == 4 && ch != '"') c.t = js_num(&j);
                    else if (ch != '"') js_skip(&j);
                    else if (idx == 0) js_str(&j, id, sizeof(id));
                    else if (idx == 1) js_str(&j, c.cs, sizeof(c.cs));
                    else if (idx == 2) js_str(&j, c.type, sizeof(c.type));
                    else if (idx == 3) js_str(&j, c.to, sizeof(c.to));
                    else if (idx == 5) js_str(&j, c.gate, sizeof(c.gate));
                    else if (idx == 6) js_str(&j, c.sid, sizeof(c.sid));
                    else js_skip(&j);
                    idx++;
                }
                int ai = ap_ready ? airport_by_id(id) : -1;
                if (ai >= 0 && c.cs[0] && swc_n < SWC_N) { c.ap = (u16)ai; swc[swc_n++] = c; }
            }
            continue;
        }
        if (seq(key, "airports") && js_eat(&j, '[')) {
            int fa = 1;
            while (js_elem(&j, &fa)) {
                if (!js_eat(&j, '[')) { js_skip(&j); continue; }
                char id[8] = ""; swa_t w; zero_bytes(&w, sizeof(w));
                int f3 = 1, idx = 0;
                while (js_elem(&j, &f3)) {
                    char c = js_peek(&j);
                    if (c == 'n') js_skip(&j);
                    else if (idx == 0 && c == '"') js_str(&j, id, sizeof(id));
                    else if (idx == 1 && c == '"') js_str(&j, w.code, sizeof(w.code));
                    else if (idx == 2 && c != '"') w.t = js_num(&j);
                    else if (idx == 3 && c == '"') js_str(&j, w.text, sizeof(w.text));
                    else if (idx == 4 && c == '"') js_str(&j, w.rvr, sizeof(w.rvr));
                    else if (idx == 5 && c == '"') js_str(&j, w.cfg, sizeof(w.cfg));
                    else js_skip(&j);
                    idx++;
                }
                int ai = ap_ready ? airport_by_id(id) : -1;
                if (ai >= 0 && swa_n < SWA_N && (w.code[0] || w.rvr[0] || w.cfg[0])) { w.ap = (u16)ai; swa[swa_n++] = w; }
            }
            continue;
        }
        if ((!flights && !events) || !js_eat(&j, '[')) { js_skip(&j); continue; }
        int f2 = 1;
        while (js_elem(&j, &f2)) {
            if (!js_eat(&j, '[')) { js_skip(&j); continue; }
            char s[6][12]; double num[4] = { 0 }; int ns = 0, nn = 0, f3 = 1;
            zero_bytes(s, sizeof(s));
            /* flights: 5 strings, 4 numbers, 2 strings; events: 6 strings, 1 number, 2 strings */
            int idx = 0;
            char tail[3][12]; zero_bytes(tail, sizeof(tail)); int nt = 0; double edct = 0, off = -1;
            while (js_elem(&j, &f3)) {
                char c = js_peek(&j);
                int str_slots = flights ? 5 : 6, num_slots = flights ? 4 : 1;
                if (idx < str_slots) { if (c == '"') js_str(&j, s[ns], sizeof(s[0])); else js_skip(&j); ns++; }
                else if (idx < str_slots + num_slots) { if (c != 'n' && c != '"') num[nn] = js_num(&j); else js_skip(&j); nn++; }
                else if (nt < 3) { if (c == '"') js_str(&j, tail[nt], sizeof(tail[0])); else js_skip(&j); nt++; }
                else if (flights && idx == 12 && c != 'n' && c != '"') edct = js_num(&j);
                else if (flights && idx == 13 && c != 'n' && c != '"') off = js_num(&j);
                else js_skip(&j);
                idx++;
            }
            int non;
            if (flights) {
                swf_t *f = swf_find(s[0], 1);
                if (!f) continue;
                f->hex = s[1][0] ? parse_hex(s[1], &non) : 0;
                scpy(f->type, s[2], sizeof(f->type)); scpy(f->from, s[3], sizeof(f->from)); scpy(f->to, s[4], sizeof(f->to));
                sb_t b; sb_init(&b, f->route, sizeof(f->route));
                scpy(f->div, tail[2], sizeof(f->div));
                f->dep_act = (u8)num[1]; f->arr_t = num[2]; f->arr_act = (u8)num[3]; f->edct = edct; f->off = (float)off;
                if (f->from[0] && f->to[0]) { sb_s(&b, f->from); sb_s(&b, " - "); sb_s(&b, f->to); }
                if (f->route[0] && f->div[0]) { sb_s(&b, " (diverted from "); sb_s(&b, f->div); sb_c(&b, ')'); }
                /* flight-plan actual times at airports the board covers */
                f->fa = f->ta = -1;
                if (ap_ready) {
                    int da = airport_by_id(f->from), aa = airport_by_id(f->to);
                    f->fa = da; f->ta = aa;
                    if (num[1] == 1 && num[0] > 0 && swim_near(da)) swim_event((u32)da, 2, f->cs, f->hex, f->type, tail[0], num[0]);
                    if (num[3] == 1 && num[2] > 0 && swim_near(aa)) swim_event((u32)aa, 1, f->cs, f->hex, f->type, tail[1], num[2]);
                }
            } else if (ap_ready) {
                int ai = airport_by_id(s[0]);
                if (!swim_near(ai) || num[0] <= 0) continue;
                u32 hex = s[3][0] ? parse_hex(s[3], &non) : 0;
                swim_event((u32)ai, s[1][0] == 'A' ? 1 : 2, s[2], hex, s[4], s[5], num[0]);
            }
        }
    }
    swim_state = 2;
    swim_early = !ap_ready;
}

/* ---- on the Airports board (draw_board in airports.h) ---------------------------- */
static const swa_t *swim_atis(u32 ai) {
    for (int i = 0; i < swa_n; i++) if (swa[i].ap == ai) return &swa[i];
    return 0;
}

/* the ATIS and low visibility, word-wrapped to w: one line, or up to five when full */
enum { SWL_N = 5 };
static char swl[SWL_N][160];
static int swim_atis_wrap(u32 ai, int full, float w) {
    const swa_t *a = !rp_on && swa_n ? swim_atis(ai) : 0;
    if (!a) return 0;
    static char all[760]; sb_t b; sb_init(&b, all, sizeof(all));
    if (a->cfg[0]) { sb_s(&b, a->cfg); sb_s(&b, ".  "); }
    if (a->rvr[0]) { sb_s(&b, "RVR "); sb_s(&b, a->rvr); sb_s(&b, " ft.  "); }
    if (a->code[0]) { sb_s(&b, "ATIS "); sb_s(&b, a->code); sb_s(&b, ": "); sb_s(&b, a->text); }
    int fs = font_pick(0, 11 * V.dpr), n = 0, maxl = full ? SWL_N : 1;
    const char *p = all;
    while (*p && n < maxl) {
        u32 len = 0, brk = 0; const char *q = p;
        char *line = swl[n];
        line[0] = 0;
        while (*q && len + 4 < sizeof(swl[0])) {
            line[len] = *q; line[len + 1] = 0;
            if (text_width(fs, line) > w && len) { line[len] = 0; break; }
            if (*q == ' ') brk = len;
            len++; q++;
        }
        if (*q && brk) { len = brk; q = p + brk + 1; line[len] = 0; }
        if (*q && n == maxl - 1) {   /* the last line that fits: end it with ... */
            while (len && text_width(fs, line) + text_width(fs, "...") > w) line[--len] = 0;
            line[len] = '.'; line[len + 1] = '.'; line[len + 2] = '.'; line[len + 3] = 0;
        }
        n++; p = q;
    }
    return n;
}

static float swim_draw_atis(u32 ai, int full, float x, float y, float w) {
    int n = swim_atis_wrap(ai, full, w);
    float u = V.dpr; int fs = font_pick(0, 11 * u);
    const swa_t *a = n ? swim_atis(ai) : 0;
    for (int i = 0; i < n; i++, y += 14 * u)
        if (y + 14 * u > bd_y0 && y < bd_y1)
            draw_text(FB, V.W, V.H, fs, x, y + 11 * u, swl[i], i == 0 && a && a->rvr[0] && !a->cfg[0] ? RGB(170, 60, 20) : RGB(80, 85, 105), 1);
    return y;
}

/* flights in the air planned to land at ai, soonest first (not ones already seen landing) */
static int swim_expected(u32 ai, double now, u16 *out, int max) {
    if (!swf_count || rp_on || now <= 0 || max <= 0) return 0;
    const char *id = airports[ai].id;
    int n = 0;
    for (int i = 0; i < SWF_N; i++) {
        const swf_t *f = &swf[i];
        if (!f->used || !f->dep_act || f->arr_act || !seq(f->to, id) || f->arr_t < now - 900 || f->arr_t > now + 7200) continue;
        int landed = 0;
        for (int k = 0; k < apev_n && !landed; k++) { const apev_t *e = &apevs[k]; if (e->ap == ai && e->kind == 1 && e->t > now - 3600 && seq(e->flight, f->cs)) landed = 1; }
        if (landed) continue;
        int j;
        if (n < max) j = n++;
        else if (swf[out[max - 1]].arr_t > f->arr_t) j = max - 1;
        else continue;
        while (j > 0 && swf[out[j - 1]].arr_t > f->arr_t) { out[j] = out[j - 1]; j--; }
        out[j] = (u16)i;
    }
    return n;
}

static float swim_draw_expected(u32 ai, double now, float x, float y, int max) {
    static u16 ix[16];
    int n = swim_expected(ai, now, ix, MIN(max, 16));
    if (!n) return y;
    float u = V.dpr;
    int fb = font_pick(1, 12 * u), fn = font_pick(0, 12 * u), fs = font_pick(0, 11 * u);
    if (y + bd_row_h > bd_y0 && y < bd_y1) draw_text(FB, V.W, V.H, fs, x, y + 12 * u, "Arriving next (FAA estimates)", RGB(90, 95, 110), 1);
    y += bd_row_h;
    char t[64]; sb_t b;
    for (int i = 0; i < n; i++, y += bd_row_h) {
        const swf_t *f = &swf[ix[i]];
        const ac_t *ac = 0;
        for (int k = 0; k < nac && !ac; k++) if ((f->hex && acs[k].addr == f->hex) || seq(acs[k].flight, f->cs)) ac = &acs[k];
        if (!(y + bd_row_h > bd_y0 + 4 * u && y < bd_y1 - 4 * u)) continue;
        sb_init(&b, t, sizeof(t)); fmt_utc(&b, f->arr_t * 1000, 0);
        draw_text(FB, V.W, V.H, fn, x, y + 12 * u, t, RGB(70, 75, 95), 1);
        draw_text(FB, V.W, V.H, fb, x + 70 * u, y + 12 * u, "ETA", RGB(120, 95, 30), 1);
        draw_text(FB, V.W, V.H, fb, x + 108 * u, y + 12 * u, f->cs, RGB(25, 30, 45), 1);
        draw_text(FB, V.W, V.H, fn, x + 190 * u, y + 12 * u, ac && ac->type[0] ? ac->type : f->type, RGB(50, 55, 70), 1);
        if (ac && ac->has_pos) {
            sb_init(&b, t, sizeof(t)); sb_f(&b, gc_dist_nm(ac->lat, ac->lon, airports[ai].lat, airports[ai].lon), 0); sb_s(&b, " nm");
            draw_text(FB, V.W, V.H, fn, x + 240 * u, y + 12 * u, t, RGB(50, 55, 70), 1);
        }
        if (f->route[0]) bd_draw(fs, x + 326 * u, y + 12 * u, f->route, RGB(60, 90, 150));
        if (ac && ac->addr == selected_addr) fill_rect(FB, V.W, V.H, (int)(bd_x0 + u), (int)y, (int)(bd_x0 + 4 * u), (int)(y + bd_row_h), RGB(40, 80, 170), 1);
        if (ac && bd_nrows < BD_ROWS) { bd_rows[bd_nrows].addr = ac->addr; bd_rows[bd_nrows].y = y; bd_nrows++; }
    }
    return y + 4 * u;
}

/* aircraft cleared to depart from ai that have not been seen taking off, the earliest first */
static int swim_cleared(u32 ai, double now, u16 *out, int max) {
    if (!swc_n || rp_on || now <= 0 || max <= 0) return 0;
    int n = 0;
    for (int i = 0; i < swc_n && n < max; i++) {
        const swc_t *c = &swc[i];
        if (c->ap != ai || now - c->t > 5400) continue;
        int gone = 0;
        for (int k = 0; k < apev_n && !gone; k++) { const apev_t *e = &apevs[k]; if (e->ap == ai && e->kind == 2 && e->t > c->t - 600 && seq(e->flight, c->cs)) gone = 1; }
        if (!gone) out[n++] = (u16)i;   /* the file is in time order */
    }
    return n;
}

static float swim_draw_cleared(u32 ai, double now, float x, float y, int max) {
    static u16 ix[16];
    int n = swim_cleared(ai, now, ix, MIN(max, 16));
    if (!n) return y;
    float u = V.dpr;
    int fb = font_pick(1, 12 * u), fn = font_pick(0, 12 * u), fs = font_pick(0, 11 * u);
    if (y + bd_row_h > bd_y0 && y < bd_y1) draw_text(FB, V.W, V.H, fs, x, y + 12 * u, "Departing next (cleared by the tower)", RGB(90, 95, 110), 1);
    y += bd_row_h;
    char t[64]; sb_t b;
    for (int i = 0; i < n; i++, y += bd_row_h) {
        const swc_t *c = &swc[ix[i]];
        const ac_t *ac = 0;
        for (int k = 0; k < nac && !ac; k++) if (seq(acs[k].flight, c->cs)) ac = &acs[k];
        if (!(y + bd_row_h > bd_y0 + 4 * u && y < bd_y1 - 4 * u)) continue;
        sb_init(&b, t, sizeof(t)); fmt_utc(&b, c->t * 1000, 0);
        draw_text(FB, V.W, V.H, fn, x, y + 12 * u, t, RGB(70, 75, 95), 1);
        draw_text(FB, V.W, V.H, fb, x + 70 * u, y + 12 * u, "CLR", RGB(40, 80, 170), 1);
        draw_text(FB, V.W, V.H, fb, x + 108 * u, y + 12 * u, c->cs, RGB(25, 30, 45), 1);
        draw_text(FB, V.W, V.H, fn, x + 190 * u, y + 12 * u, c->type, RGB(50, 55, 70), 1);
        sb_init(&b, t, sizeof(t));
        if (c->gate[0]) { sb_s(&b, "gate "); sb_s(&b, c->gate); }
        draw_text(FB, V.W, V.H, fn, x + 240 * u, y + 12 * u, t, RGB(50, 55, 70), 1);
        sb_init(&b, t, sizeof(t));
        if (c->sid[0]) { sb_s(&b, c->sid); sb_s(&b, "  "); }
        if (c->to[0]) { sb_s(&b, "to "); sb_s(&b, c->to); }
        bd_draw(fs, x + 326 * u, y + 12 * u, t, RGB(60, 90, 150));
        if (ac && ac->addr == selected_addr) fill_rect(FB, V.W, V.H, (int)(bd_x0 + u), (int)y, (int)(bd_x0 + 4 * u), (int)(y + bd_row_h), RGB(40, 80, 170), 1);
        if (ac && bd_nrows < BD_ROWS) { bd_rows[bd_nrows].addr = ac->addr; bd_rows[bd_nrows].y = y; bd_nrows++; }
    }
    return y + 4 * u;
}
