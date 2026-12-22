/* Arrivals and departures at the airports around the receiver, and the
 * Airports board.
 *
 * Every position the replay store keeps (replay.h: the trail history at page
 * load and each aircraft.json update) is checked once: an aircraft within
 * 2,200 ft of an airport's elevation, lined up with one of its runways
 * (track within 25 degrees, within 0.6 nm of the centreline) and descending
 * on short final or touching down counts as an arrival on that runway; one
 * climbing out over the runway or lifting off counts as a departure. The board
 * lists the last hour (before the replay time while the replay is on) by
 * airport, with the runways in use.
 *
 * A go-around: an aircraft on final for a runway of 4,000 ft or longer (track
 * within 20 degrees, within 0.8 nm of the centreline, 0.3 to 6 nm out, under
 * 1,500 ft above the airport) that then climbs 500 ft above the lowest it got,
 * at over 300 ft/min, within 5 minutes and without touching down, having been
 * below 1,000 ft. The extras service uses the same rules for its alerts
 * (extras/approach.py).
 *
 * A pinned airport also shows its approaches: the aircraft lined up with each
 * runway out to 20 nm, by distance, with the time to the threshold at their
 * speed and the gap to the one ahead. */

static float sb_x0;   /* sidebar.h */
static int swim_state;   /* swim.h */

typedef struct { u32 addr; char flight[10], type[8]; u16 ap, rwy; u8 kind, end, src; double t; } apev_t;   /* kind 1 arrival, 2 departure, 3 go-around; src 1: reported by the FAA (swim.h) */
#define APEV_N 512
static apev_t apevs[APEV_N];
static int apev_n, apev_head;
static u32 *ap_near, nap_near;      /* airports within 300 nm of the receiver; all of them when its position is not known */
static u16 *ap_grid0, *ap_grid_n;   /* 0.25 degree cells over the 300 nm box (or the world): first index into ap_cell, count */
static u32 *ap_cell;
static double ap_glat0, ap_glon0;
static int ap_gw, ap_gh, ap_ready;
#define AP_CELL 0.25

static void airports_index(void) {
    if (ap_ready || aero_state != 2 || !(have_rx || no_rx) || !nairport) return;
    ap_ready = 1;
    double dlat = 5.2, dlon = 5.2 / MAX(0.2, cos_(rx_lat * PI / 180));
    ap_glat0 = rx_lat - dlat; ap_glon0 = rx_lon - dlon;
    ap_gh = (int)(2 * dlat / AP_CELL) + 1; ap_gw = (int)(2 * dlon / AP_CELL) + 1;
    if (ap_gw > 400) ap_gw = 400;
    if (!have_rx) { ap_glat0 = -90; ap_glon0 = -180; ap_gh = (int)(180 / AP_CELL) + 1; ap_gw = (int)(360 / AP_CELL) + 1; }
    u32 cells = (u32)(ap_gw * ap_gh);
    ap_grid0 = xcalloc(cells * 2 * sizeof(u16)); ap_grid_n = ap_grid0 ? ap_grid0 + cells : 0;
    ap_near = xmalloc(nairport * 4);
    if (!ap_grid0 || !ap_near) return;
    for (u32 i = 0; i < nairport; i++) {
        airport_t *a = &airports[i];
        if (!a->nr || (have_rx && (fabs_(a->lat - rx_lat) > dlat || fabs_(a->lon - rx_lon) > dlon))) continue;
        ap_near[nap_near++] = i;
    }
    /* counting sort into cells */
    for (u32 k = 0; k < nap_near; k++) {
        airport_t *a = &airports[ap_near[k]];
        int cx = (int)((a->lon - ap_glon0) / AP_CELL), cy = (int)((a->lat - ap_glat0) / AP_CELL);
        if (cx >= 0 && cy >= 0 && cx < ap_gw && cy < ap_gh) ap_grid_n[cy * ap_gw + cx]++;
    }
    ap_cell = xmalloc((nap_near + 1) * 4);
    if (!ap_cell) return;
    u32 at = 0;
    for (u32 c = 0; c < cells; c++) { ap_grid0[c] = (u16)MIN(at, 65535); at += ap_grid_n[c]; ap_grid_n[c] = 0; }
    for (u32 k = 0; k < nap_near; k++) {
        airport_t *a = &airports[ap_near[k]];
        int cx = (int)((a->lon - ap_glon0) / AP_CELL), cy = (int)((a->lat - ap_glat0) / AP_CELL);
        if (cx >= 0 && cy >= 0 && cx < ap_gw && cy < ap_gh) { u32 c = (u32)(cy * ap_gw + cx); ap_cell[ap_grid0[c] + ap_grid_n[c]++] = ap_near[k]; }
    }
}

static void apev_add(const rp_id *r, u16 ap, u16 rwy, u8 end, u8 kind, double t) {
    for (int i = 0; i < apev_n; i++) {   /* the same arrival or departure seen again: keep one */
        apev_t *e = &apevs[(apev_head - 1 - i + APEV_N) % APEV_N];
        /* the FAA reported this one at another airport: the FAA is right */
        if (e->src && e->ap != ap && e->kind == kind && fabs_(e->t - t) < 900 && (e->addr == r->addr || (r->flight[0] && seq(e->flight, r->flight)))) return;
        if ((e->addr == r->addr || (r->flight[0] && seq(e->flight, r->flight))) && e->ap == ap && e->kind == kind && fabs_(e->t - t) < 900) {
            if (e->src) { if (e->rwy == 0xffff) { e->rwy = rwy; e->end = end; } if (!e->addr) e->addr = r->addr; return; }   /* the FAA's report wins */
            if (kind == 1 && t > e->t) { e->t = t; e->rwy = rwy; e->end = end; }   /* arrivals: the latest (touchdown) */
            return;
        }
    }
    apev_t *e = &apevs[apev_head];
    const char *cs = rp_flight_at(r, (float)(t - rp_base));   /* the callsign it had then, not the one it has now */
    e->addr = r->addr; scpy(e->flight, cs[0] ? cs : r->hex, sizeof(e->flight)); scpy(e->type, r->type, sizeof(e->type));
    e->ap = ap; e->rwy = rwy; e->end = end; e->kind = kind; e->t = t; e->src = 0;
    apev_head = (apev_head + 1) % APEV_N;
    if (apev_n < APEV_N) apev_n++;
}

/* go-arounds in the last minutes, for the ring (insights.h) */
#define GA_N 16
static struct { u32 addr; double t; } ga_list[GA_N];
static int ga_head;
static void ga_note(u32 addr, double t) { ga_list[ga_head].addr = addr; ga_list[ga_head].t = t; ga_head = (ga_head + 1) % GA_N; }
static int ga_recent(u32 addr) {
    double now = rp_on ? rp_t : json_now;
    for (int i = 0; i < GA_N; i++) if (ga_list[i].addr == addr && ga_list[i].t <= now + 5 && now - ga_list[i].t < 600) return 1;
    return 0;
}

/* is point k of r an arrival or a departure at a nearby airport? */
/* light aircraft and helicopters: their practice approaches and touch-and-goes are not go-arounds */
static int ap_light(u32 addr) {
    const ac_t *a = ac_find(addr);
    if (!a) return 0;
    if (a->cat[0]) return seq(a->cat, "A1") || a->cat[0] == 'B' || seq(a->cat, "A7");
    return a->desc[0] == 'H' || a->desc[2] == 'P';
}

static void ap_check(rp_id *r, u32 k) {
    const rp_pt *p = &r->p[k], *q = &r->p[k - 1];
    float dt = p->t - q->t;
    if (dt <= 0 || dt > 60) return;
    if (p->alt > 12000 || (p->alt < 0 && q->alt < 0)) return;   /* high, or taxiing */
    double lat = merc_lat(p->my), lon = merc_lon(p->mx), qlat = merc_lat(q->my), qlon = merc_lon(q->mx);
    double cl = cos_(lat * PI / 180);
    double vx = (lon - qlon) * 60 * cl, vy = (lat - qlat) * 60, vlen = sqrt_(vx * vx + vy * vy);
    if (vlen < 0.02) return;   /* under about 1 kt a minute: not moving */
    double gs = vlen / (dt / 3600.0);
    if (gs < 40 || gs > 400) return;
    vx /= vlen; vy /= vlen;
    /* climb or descent rate over at least 20 s: altitudes come in 25 ft steps, so
     * neighbouring points 4 s apart would make a level aircraft look like it
     * climbs at 375 ft/min */
    float rate = 0;
    if (p->alt >= 0) {
        u32 m = k - 1;
        while (m > 0 && p->t - r->p[m].t < 20 && k - m < 30) m--;
        const rp_pt *o = &r->p[m];
        float dt2 = p->t - o->t;
        if (o->alt >= 0 && dt2 >= 12 && dt2 <= 90) rate = (p->alt - o->alt) / dt2 * 60;
        else if (q->alt >= 0 && fabs_(p->alt - q->alt) > 60) rate = (p->alt - q->alt) / dt * 60;
    }
    int landing = q->alt >= 0 && p->alt == -1, liftoff = q->alt == -1 && p->alt >= 0;
    if (r->fin_on) {   /* on final before: a go-around if it climbs away without touching down */
        if (p->alt == -1 || p->t - r->fin_t > 300) r->fin_on = 0;
        else if (p->alt >= 0) {
            float agl = p->alt - airports[r->fin_ap].elev;
            if (agl < r->fin_min) r->fin_min = agl;
            if (r->fin_min < 1000 && agl > r->fin_min + 500 && rate > 300 && ap_light(r->addr)) r->fin_on = 0;   /* pattern work */
            else if (r->fin_min < 1000 && agl > r->fin_min + 500 && rate > 300) {
                double t = rp_base + p->t;
                for (int i = 0; i < apev_n; i++) {   /* the descent was not an arrival after all */
                    apev_t *e = &apevs[i];
                    if (e->addr == r->addr && e->ap == r->fin_ap && e->kind == 1 && !e->src && e->t > t - 400) e->t = -1e18;
                }
                apev_add(r, r->fin_ap, r->fin_rwy, r->fin_end, 3, t);
                ga_note(r->addr, t);
                r->fin_on = 0; r->ga_on = 1; r->ga_ap = r->fin_ap; r->ga_t = p->t;
            }
        }
    }
    int cx0 = (int)((lon - ap_glon0) / AP_CELL), cy0 = (int)((lat - ap_glat0) / AP_CELL);
    for (int cy = cy0 - 1; cy <= cy0 + 1; cy++)
        for (int cx = cx0 - 1; cx <= cx0 + 1; cx++) {
            if (cx < 0 || cy < 0 || cx >= ap_gw || cy >= ap_gh) continue;
            u32 c = (u32)(cy * ap_gw + cx);
            for (u32 m = 0; m < ap_grid_n[c]; m++) {
                u32 ai = ap_cell[ap_grid0[c] + m];
                airport_t *a = &airports[ai];
                double ax = (lon - a->lon) * 60 * cl, ay = (lat - a->lat) * 60;
                if (ax * ax + ay * ay > 13.0 * 13.0) continue;
                float agl = p->alt < 0 ? 0 : p->alt - a->elev;
                if (agl > 4500 || agl < -300) continue;
                /* the runway end each matches best (the least off its centre line), so an
                 * aircraft between parallel runways goes on the one it is lined up with */
                int fw = -1, aw = -1, dw = -1, fe = 0, ae = 0, de = 0;
                double foff = 1e9, aoff = 1e9, doff = 1e9;
                for (u32 w = 0; w < a->nr; w++) {
                    rwy_t *rw = &rwys[ap_rwys[a->r0 + w]];
                    double ex = (rw->lon2 - rw->lon1) * 60 * cl, ey = (rw->lat2 - rw->lat1) * 60, len = sqrt_(ex * ex + ey * ey);
                    if (len < 0.1) continue;
                    ex /= len; ey /= len;
                    for (int end = 0; end < 2; end++) {   /* end 0: threshold 1, heading towards end 2 */
                        double ux = end ? -ex : ex, uy = end ? -ey : ey;
                        double align = vx * ux + vy * uy;
                        if (align < 0.906) continue;   /* track within 25 degrees */
                        double tx = (lon - (end ? rw->lon2 : rw->lon1)) * 60 * cl, ty = (lat - (end ? rw->lat2 : rw->lat1)) * 60;
                        double along = tx * ux + ty * uy, lat_off = fabs_(tx * uy - ty * ux);
                        /* Arrivals: on the extended centreline out to 10 nm, at or below a
                         * generous 3-degree glide path (318 ft/nm) plus 800 ft.
                         * Departures: off the runway out to 8 nm past its end, below a
                         * climb of 1,000 ft/nm plus 1,200 ft; aircraft start turning
                         * after a few miles, so the lateral limit widens with distance. */
                        double before = -along, past = along - len;
                        if (len >= 0.66 && align >= 0.94 && before > 0.3 && before < 6 && lat_off < 0.8 && agl < 1500 && p->alt >= 0 && lat_off < foff) {
                            foff = lat_off; fw = (int)ap_rwys[a->r0 + w]; fe = end;
                        }
                        /* the wider limits only at runways of 4,000 ft and longer: small strips
                         * keep close-in limits, so low flying near them is not taken for traffic */
                        int big = len >= 0.66;
                        double arr_out = big ? 10 : 3.5, dep_out = big ? 8 : 3;
                        if ((rate < -250 || landing) && along > -arr_out && along < len
                            && lat_off < 0.6 + MAX(0, before - 2) * 0.08
                            && agl < (big ? 800 + MAX(0, before) * 318 : 1100)) {
                            if (lat_off < aoff) { aoff = lat_off; aw = (int)ap_rwys[a->r0 + w]; ae = end; }
                        }
                        else if ((rate > 250 || liftoff) && along > -0.3 && past < dep_out
                            && !(r->fin_on && r->fin_ap == ai) && !(r->ga_on && r->ga_ap == ai && p->t - r->ga_t < 300)   /* climbing away from a go-around */
                            && lat_off < 0.6 + MAX(0, past - 1) * 0.15
                            && agl < (big ? 1200 + MAX(0, past) * 1000 : 1600)
                            && (past < 3 || align > 0.94)) {   /* beyond 3 nm: within 20 degrees */
                            if (lat_off < doff) { doff = lat_off; dw = (int)ap_rwys[a->r0 + w]; de = end; }
                        }
                    }
                }
                if (fw >= 0) {
                    if (!r->fin_on || r->fin_ap != ai || r->fin_rwy != fw || r->fin_end != fe) {
                        r->fin_ap = (u16)ai; r->fin_rwy = (u16)fw; r->fin_end = (u8)fe; r->fin_min = agl;
                    }
                    r->fin_on = 1; r->fin_t = p->t; r->fin_min = MIN(r->fin_min, agl);
                }
                if (aw >= 0) apev_add(r, (u16)ai, (u16)aw, (u8)ae, 1, rp_base + p->t);
                else if (dw >= 0) apev_add(r, (u16)ai, (u16)dw, (u8)de, 2, rp_base + p->t);
            }
        }
}

/* the new points of every aircraft; at most a slice each call so a big history load does not stall a frame */
static void airports_update(void) {
    airports_index();
    if (!ap_ready || !ap_cell) return;
    u32 budget = 20000;
    for (int i = 0; i < rp_nid && budget; i++) {
        rp_id *r = &rp_ids[i];
        if (r->proc < 1) r->proc = 1;
        while (r->proc < r->n && budget) { ap_check(r, r->proc); r->proc++; budget--; }
    }
}

/* the runway end an event used, as "17L" */
static const char *ev_runway(const apev_t *e) { return e->rwy < nrwy ? (e->end ? rwys[e->rwy].e2 : rwys[e->rwy].e1) : ""; }

/* the latest arrival or departure of an aircraft within the last 20 minutes (info panel) */
static const apev_t *ap_last_event(u32 addr, double t_now) {
    const apev_t *best = 0;
    for (int i = 0; i < apev_n; i++) {
        const apev_t *e = &apevs[i];
        if (e->addr == addr && e->t <= t_now + 5 && t_now - e->t < 1200 && (!best || e->t > best->t)) best = e;
    }
    return best;
}

/* ---- the Airports board --------------------------------------------------------- */
static int show_board;
static float bd_x0, bd_y0, bd_x1, bd_y1, bd_row_h, bd_scroll, bd_scroll_max;
#define BD_ROWS 64
static struct { u32 addr; float y; } bd_rows[BD_ROWS];
static int bd_nrows;

/* board text cut to the panel's width (a phone), with "..." where cut; nothing if under 3 characters fit */
static void bd_draw(int f, float x, float y, const char *t, u32 col) {
    float room = bd_x1 - 8 * V.dpr - x;
    if (text_width(f, t) <= room) { draw_text(FB, V.W, V.H, f, x, y, t, col, 1); return; }
    char c[160]; int n = 0;
    while (t[n] && n < 150) { c[n] = t[n]; n++; }
    while (n > 2) {
        c[n] = '.'; c[n + 1] = '.'; c[n + 2] = '.'; c[n + 3] = 0;
        if (text_width(f, c) <= room) { draw_text(FB, V.W, V.H, f, x, y, c, col, 1); return; }
        n--;
    }
}

static void board_layout(float h) {
    float u = V.dpr, w = MIN(470 * u, V.W - 20 * u);
    bd_x1 = V.W - 10 * u; bd_x0 = bd_x1 - w;
    if (show_list > 0 && !compact && sb_x0 - 8 * u > w + 10 * u) { bd_x1 = sb_x0 - 8 * u; bd_x0 = bd_x1 - w; }
    bd_y0 = toolbar_y1 + 10 * u;
    float avail = V.H - 40 * u - bd_y0 - bars_h;
    bd_scroll_max = MAX(0, h - avail);
    bd_scroll = CLAMP(bd_scroll, 0, bd_scroll_max);
    bd_y1 = bd_y0 + MIN(h, avail);
}

/* Choosing an airport: typing while the board is open searches by code or name;
 * clicking an airport's heading pins it (saved, and in the page link). */
static char bd_q[24];                 /* typed text, upper case */
static int bd_pin = -1;               /* pinned airport (index into airports), or -1 */
static char bd_pin_id[9];             /* its ident, kept until aero.bin has loaded */
#define BD_HDRS 16
static struct { int ap; float y0, y1; } bd_hdr[BD_HDRS];
static int bd_nhdr;
static void settings_save(void);

static char up_c(char c) { return c >= 'a' && c <= 'z' ? (char)(c - 32) : c; }
static int ci_eq(const char *a, const char *b) { while (*a && *b && up_c(*a) == up_c(*b)) { a++; b++; } return !*a && !*b; }
static int ci_prefix(const char *s, const char *p) { while (*p && up_c(*s) == up_c(*p)) { s++; p++; } return !*p; }
static int ci_has(const char *s, const char *p) { for (; *s; s++) if (ci_prefix(s, p)) return 1; return !*p; }

/* an airport by its ident ("KOKC"), or a three-letter US code ("OKC" -> KOKC) */
static int airport_by_id(const char *id) {
    if (!id[0]) return -1;
    char k[10]; sb_t b; sb_init(&b, k, sizeof(k)); sb_c(&b, 'K'); sb_s(&b, id);
    int three = slen(id) == 3;
    for (u32 i = 0; i < nairport; i++) if (ci_eq(airports[i].id, id)) return (int)i;
    if (three) for (u32 i = 0; i < nairport; i++) if (ci_eq(airports[i].id, k)) return (int)i;
    return -1;
}
static float la_btn[4][4];   /* the List: Arrivals / Departures / Both / Off buttons: x0, y0, x1, y1 */
static int la_nbtn;
static float bp_btn[4];      /* "Board page": opens board.html for the pinned airport (x1 0: not shown) */
static void board_pin(int ap) {
    if (ap < 0 || (bd_pin >= 0 && ap != bd_pin)) { list_ap_dir = 0; list_ap_id[0] = 0; }   /* the list filter goes with the pin */
    bd_pin = ap; bd_scroll = 0;
    if (ap >= 0) scpy(bd_pin_id, airports[ap].id, sizeof(bd_pin_id)); else bd_pin_id[0] = 0;
    bd_q[0] = 0;
    settings_save();
}
/* how well an airport matches the typed text: 0 not at all, higher is better */
static int ap_match(const airport_t *a) {
    if (!bd_q[0]) return 0;
    if (ci_eq(a->id, bd_q) || (slen(bd_q) == 3 && a->id[0] == 'K' && ci_eq(a->id + 1, bd_q))) return 4;
    if (ci_prefix(a->id, bd_q) || (a->id[0] == 'K' && ci_prefix(a->id + 1, bd_q))) return 3;
    if (ci_prefix(a->name, bd_q)) return 2;
    return slen(bd_q) >= 2 && ci_has(a->name, bd_q) ? 1 : 0;
}
/* keys while the board is open: letters and digits search, Backspace deletes,
 * Enter pins the first match, Esc clears (then closes the board) */
static int board_key(int code, int ch) {
    u32 n = slen(bd_q);
    if (code == 27) { if (bd_q[0]) { bd_q[0] = 0; return 1; } if (bd_pin >= 0) { board_pin(-1); return 1; } return 0; }
    if (code == 8) { if (n) { bd_q[n - 1] = 0; bd_scroll = 0; } return 1; }
    if (code == 13) { if (bd_nhdr && bd_q[0]) board_pin(bd_hdr[0].ap); return 1; }
    if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || (ch == ' ' && n)) {
        if (n + 1 < sizeof(bd_q)) { bd_q[n] = up_c((char)ch); bd_q[n + 1] = 0; bd_scroll = 0; }
        return 1;
    }
    return 0;
}

/* swim.h: the FAA's ATIS, visibility and expected arrivals for an airport */
static int swim_atis_wrap(u32 ai, int full, float w);
static float swim_draw_atis(u32 ai, int full, float x, float y, float w);
static int swim_expected(u32 ai, double now, u16 *out, int max);
static float swim_draw_expected(u32 ai, double now, float x, float y, int max);
static int swim_cleared(u32 ai, double now, u16 *out, int max);
static float swim_draw_cleared(u32 ai, double now, float x, float y, int max);
static int faa_delays_at(u32 ai);                                 /* faa.h */
static float faa_draw_delays(u32 ai, float x, float y, float w);

/* ---- approaches to a pinned airport ---------------------------------------------- */
#define FIN_ENDS 4
#define FIN_AC 8
static struct { u16 rwy; u8 end; int n; struct { u32 addr; float d, gs; } ac[FIN_AC]; } fin_e[FIN_ENDS];
static int fin_ne;
static void approach_scan_n(u32 ai, int keep) {
    fin_ne = 0;
    const airport_t *a = &airports[ai];
    double cl = cos_(a->lat * PI / 180);
    u16 longest = 0;
    for (u32 w = 0; w < a->nr; w++) longest = MAX(longest, rwys[ap_rwys[a->r0 + w]].lft);
    for (int i = 0; i < nac; i++) {
        const ac_t *c = &acs[i];
        if (!c->has_pos || !c->has_track || !c->has_alt || c->ground || fabs_(c->lat - a->lat) > 0.4) continue;
        if (c->has_rate && c->rate > 800) continue;   /* climbing out */
        double s, co; sincos_(c->track * PI / 180, &s, &co);
        float agl = c->alt - a->elev;
        int bw = -1, be = 0; double bd = 0, boff = 1e9;
        for (u32 w = 0; w < a->nr; w++) {
            const rwy_t *rw = &rwys[ap_rwys[a->r0 + w]];
            double ex = (rw->lon2 - rw->lon1) * 60 * cl, ey = (rw->lat2 - rw->lat1) * 60, len = sqrt_(ex * ex + ey * ey);
            if (len < 0.3) continue;
            ex /= len; ey /= len;
            for (int end = 0; end < 2; end++) {
                double ux = end ? -ex : ex, uy = end ? -ey : ey;
                if (s * ux + co * uy < 0.94) continue;   /* track within 20 degrees */
                double tx = (c->lon - (end ? rw->lon2 : rw->lon1)) * 60 * cl, ty = (c->lat - (end ? rw->lat2 : rw->lat1)) * 60;
                double before = -(tx * ux + ty * uy), off = fabs_(tx * uy - ty * ux);
                if (before < 0 || before > 20 || off > 0.8 + before * 0.08 || agl > 400 + before * 400 || agl < -200) continue;
                /* a short runway right beside a long one (KOKC's closed 3,079 ft 18/36, 0.1 nm from 17R):
                 * an aircraft lined up with both is taken to be landing on the long one */
                if (rw->lft * 2 < longest) off += 0.25;
                if (off < boff) { boff = off; bw = (int)ap_rwys[a->r0 + w]; be = end; bd = before; }
            }
        }
        if (bw < 0) continue;
        int k = 0;
        while (k < fin_ne && !(fin_e[k].rwy == bw && fin_e[k].end == be)) k++;
        if (k == fin_ne) { if (fin_ne == FIN_ENDS) continue; fin_e[k].rwy = (u16)bw; fin_e[k].end = (u8)be; fin_e[k].n = 0; fin_ne++; }
        if (fin_e[k].n == FIN_AC) continue;
        int j = fin_e[k].n++;
        while (j > 0 && fin_e[k].ac[j - 1].d > bd) { fin_e[k].ac[j] = fin_e[k].ac[j - 1]; j--; }
        fin_e[k].ac[j].addr = c->addr; fin_e[k].ac[j].d = (float)bd; fin_e[k].ac[j].gs = c->has_gs ? c->gs : 0;
    }
    for (int i = 1; i < fin_ne; i++) for (int j = i; j > 0 && fin_e[j].n > fin_e[j - 1].n; j--) {   /* the busiest first */
        char tmp[sizeof(fin_e[0])]; copy_bytes(tmp, &fin_e[j], sizeof(tmp)); copy_bytes(&fin_e[j], &fin_e[j - 1], sizeof(tmp)); copy_bytes(&fin_e[j - 1], tmp, sizeof(tmp));
    }
    fin_ne = MIN(fin_ne, keep);
}
static void approach_scan(u32 ai) { approach_scan_n(ai, 2); }
static float approach_height(void) {
    float u = V.dpr, h = 0;
    for (int k = 0; k < fin_ne; k++) h += 40 * u + fin_e[k].n * bd_row_h;
    return h;
}
static const char *rwy_end_name(u16 rwy, u8 end) { return rwy < nrwy ? (end ? rwys[rwy].e2 : rwys[rwy].e1) : ""; }
static float approach_draw(float x, float y, float w) {
    float u = V.dpr;
    int fb = font_pick(1, 12 * u), fn = font_pick(0, 12 * u), fs = font_pick(0, 10 * u), fl = font_pick(1, 10 * u);
    char t[64]; sb_t b;
    for (int k = 0; k < fin_ne; k++) {
        float x0 = x + 74 * u, x1 = x + w - 10 * u, sy = y + 22 * u;
        if (y + 40 * u > bd_y0 && y < bd_y1) {
            sb_init(&b, t, sizeof(t)); sb_s(&b, "Final "); sb_s(&b, rwy_end_name(fin_e[k].rwy, fin_e[k].end));
            draw_text(FB, V.W, V.H, fb, x, sy + 4 * u, t, RGB(30, 110, 60), 1);
            fill_rect(FB, V.W, V.H, (int)x0, (int)(sy - u), (int)x1, (int)(sy + u), RGB(150, 160, 180), 1);
            for (int m = 0; m <= 20; m += 5) {   /* nm from the threshold, which is on the left */
                float tx = x0 + (x1 - x0) * m / 20.0f;
                fill_rect(FB, V.W, V.H, (int)tx, (int)(sy - 3 * u), (int)(tx + u), (int)(sy + 3 * u), RGB(120, 130, 150), 1);
                sb_init(&b, t, sizeof(t)); sb_i(&b, m); if (m == 20) sb_s(&b, " nm");
                draw_text(FB, V.W, V.H, fs, tx - (m ? text_width(fs, t) / 2 : 0), sy + 13 * u, t, RGB(110, 115, 130), 1);
            }
            for (int i = 0; i < fin_e[k].n; i++) {
                const ac_t *c = ac_find(fin_e[k].ac[i].addr);
                float px = x0 + (x1 - x0) * MIN(fin_e[k].ac[i].d, 20) / 20.0f, tri[6] = { px - 5 * u, sy, px + 4 * u, sy - 5 * u, px + 4 * u, sy + 5 * u };
                acc_poly(&ACC, tri, 3); acc_fill(&ACC, FB, c && c->addr == selected_addr ? RGB(40, 80, 170) : RGB(30, 110, 60), 1);
                const char *nm = c ? (c->flight[0] ? c->flight : c->hex) : "";
                draw_text(FB, V.W, V.H, fl, px - text_width(fl, nm) / 2, sy - (i & 1 ? 14 : 8) * u, nm, RGB(25, 30, 45), 1);
            }
        }
        y += 40 * u;
        for (int i = 0; i < fin_e[k].n; i++, y += bd_row_h) {
            const ac_t *c = ac_find(fin_e[k].ac[i].addr);
            if (!c || !(y + bd_row_h > bd_y0 + 4 * u && y < bd_y1 - 4 * u)) continue;
            float d = fin_e[k].ac[i].d, gs = fin_e[k].ac[i].gs;
            draw_text(FB, V.W, V.H, fb, x + 108 * u, y + 12 * u, c->flight[0] ? c->flight : c->hex, RGB(25, 30, 45), 1);
            draw_text(FB, V.W, V.H, fn, x + 190 * u, y + 12 * u, c->type, RGB(50, 55, 70), 1);
            sb_init(&b, t, sizeof(t)); sb_f(&b, d, 1); sb_s(&b, " nm");
            draw_text(FB, V.W, V.H, fn, x + 240 * u, y + 12 * u, t, RGB(50, 55, 70), 1);
            if (gs > 40) {   /* time to the threshold at its speed */
                int sec = (int)(d / gs * 3600 + 0.5);
                sb_init(&b, t, sizeof(t)); sb_i(&b, sec / 60); sb_c(&b, ':'); if (sec % 60 < 10) sb_c(&b, '0'); sb_i(&b, sec % 60);
                draw_text(FB, V.W, V.H, fn, x + 70 * u, y + 12 * u, t, RGB(70, 75, 95), 1);
            }
            sb_init(&b, t, sizeof(t));
            if (i) { sb_s(&b, "gap "); sb_f(&b, d - fin_e[k].ac[i - 1].d, 1); sb_s(&b, " nm"); }
            sb_s(&b, b.n ? "   " : ""); fmt_alt(&b, c);
            bd_draw(fs, x + 300 * u, y + 12 * u, t, RGB(60, 90, 150));
            if (c->addr == selected_addr) fill_rect(FB, V.W, V.H, (int)(bd_x0 + u), (int)y, (int)(bd_x0 + 4 * u), (int)(y + bd_row_h), RGB(40, 80, 170), 1);
            if (bd_nrows < BD_ROWS) { bd_rows[bd_nrows].addr = c->addr; bd_rows[bd_nrows].y = y; bd_nrows++; }
        }
    }
    return y;
}

static void draw_board(void) {
    bd_x1 = 0; bd_nrows = 0; bd_nhdr = 0;
    if (!show_board) return;
    if (bd_pin < 0 && bd_pin_id[0] && ap_ready) { bd_pin = airport_by_id(bd_pin_id); if (bd_pin < 0) bd_pin_id[0] = 0; }
    float u = V.dpr;
    double t1 = rp_on ? rp_t : json_now > 0 ? json_now : 0, t0 = t1 - 3600;
    /* airports with events in the hour, busiest first */
    static u16 aps[64]; static int cnt[64], narr[64], ndep[64];
    int na = 0;
    for (int i = 0; i < apev_n; i++) {
        apev_t *e = &apevs[i];
        if (e->t < t0 || e->t > t1) continue;
        int k = 0;
        while (k < na && aps[k] != e->ap) k++;
        if (k == na) { if (na == 64) continue; aps[na] = e->ap; cnt[na] = narr[na] = ndep[na] = 0; na++; }
        cnt[k]++; if (e->kind == 1) narr[k]++; else if (e->kind == 2) ndep[k]++;
    }
    for (int i = 1; i < na; i++) for (int j = i; j > 0 && cnt[j] > cnt[j - 1]; j--) {
        u16 ta = aps[j]; aps[j] = aps[j - 1]; aps[j - 1] = ta;
        int tc = cnt[j]; cnt[j] = cnt[j - 1]; cnt[j - 1] = tc;
        tc = narr[j]; narr[j] = narr[j - 1]; narr[j - 1] = tc;
        tc = ndep[j]; ndep[j] = ndep[j - 1]; ndep[j - 1] = tc;
    }
    /* a pinned airport, or the ones matching the typed text, instead of the busiest */
    int mode = bd_q[0] ? 2 : bd_pin >= 0 ? 1 : 0, nm = 0;
    if (mode) {
        static u16 mp[16]; static int mc[16], ma[16], md[16], ms[16];
        if (mode == 1) { mp[0] = (u16)bd_pin; ms[0] = 9; nm = 1; }
        else {
            /* nearby airports first (they can have movements), then any exact code */
            for (u32 k = 0; k <= nap_near; k++) {
                int ai = k < nap_near ? (int)ap_near[k] : airport_by_id(bd_q);
                if (ai < 0) continue;
                int sc = ap_match(&airports[ai]);
                if (!sc) continue;
                int dup = 0; for (int m = 0; m < nm; m++) if (mp[m] == ai) dup = 1;
                if (dup) continue;
                int c = 0; for (int m = 0; m < na; m++) if (aps[m] == ai) c = cnt[m];
                /* insert by score, then movements */
                int at = nm < 16 ? nm++ : 15;
                if (at == 15 && (ms[15] > sc || (ms[15] == sc && mc[15] >= c))) continue;
                while (at > 0 && (ms[at - 1] < sc || (ms[at - 1] == sc && mc[at - 1] < c))) {
                    mp[at] = mp[at - 1]; ms[at] = ms[at - 1]; mc[at] = mc[at - 1]; at--;
                }
                mp[at] = (u16)ai; ms[at] = sc; mc[at] = c;
            }
        }
        for (int m = 0; m < nm; m++) {
            mc[m] = ma[m] = md[m] = 0;
            for (int k = 0; k < na; k++) if (aps[k] == mp[m]) { mc[m] = cnt[k]; ma[m] = narr[k]; md[m] = ndep[k]; }
        }
        na = MIN(nm, 12);
        for (int m = 0; m < na; m++) { aps[m] = mp[m]; cnt[m] = mc[m]; narr[m] = ma[m]; ndep[m] = md[m]; }
    }
    int fh = font_pick(1, 13 * u), fb = font_pick(1, 12 * u), fn = font_pick(0, 12 * u), fs = font_pick(0, 11 * u);
    bd_row_h = 17 * u;
    float hdr = 30 * u + 20 * u, aph = 38 * u;
    int shown_ap = MIN(na, 12), per = (mode == 1 || (mode == 2 && na == 1)) ? 30 : 6;
    float h = hdr + 8 * u;
    float atis_w = MIN(470 * u, V.W - 20 * u) - 24 * u;
    for (int k = 0; k < shown_ap; k++) {
        h += aph + MAX(MIN(cnt[k], per), mode ? 1 : 0) * bd_row_h + 6 * u;
        h += swim_atis_wrap(aps[k], per > 6, atis_w) * 14 * u;
        h += faa_delays_at(aps[k]) * 14 * u;
        if (per > 6) {
            u16 tmp[12]; int ne = swim_expected(aps[k], t1, tmp, 12); if (ne) h += (ne + 1) * bd_row_h + 4 * u;
            ne = swim_cleared(aps[k], t1, tmp, 12); if (ne) h += (ne + 1) * bd_row_h + 4 * u;
            approach_scan(aps[k]); h += approach_height();
        }
    }
    if (!na) h += 60 * u;
    board_layout(h);
    panel(bd_x0, bd_y0, bd_x1, bd_y1);
    float x = bd_x0 + 12 * u, y = bd_y0 + 20 * u - bd_scroll;
    char t[160]; sb_t b;
    sb_init(&b, t, sizeof(t)); sb_s(&b, "Arrivals and departures, last hour");
    if (swim_state == 2 && !compact) sb_s(&b, "  (FAA: reported by the FAA)");
    if (rp_on) { sb_s(&b, " to "); fmt_utc(&b, rp_t * 1000, 0); }
    if (y > bd_y0) bd_draw(fh, x, y, t, RGB(25, 35, 70));
    {   /* the airport search line */
        float sy = y + 20 * u;
        sb_init(&b, t, sizeof(t));
        u32 col = RGB(90, 95, 110);
        if (bd_q[0]) { sb_s(&b, "Airport: "); sb_s(&b, bd_q); sb_c(&b, '_'); sb_s(&b, "   Enter pins the first, Esc clears"); col = RGB(40, 80, 170); }
        else if (mode == 1) {   /* the pinned airport, and buttons to keep the list and map to its traffic */
            la_nbtn = 0; bp_btn[2] = 0;
            sb_s(&b, compact ? "List:" : "Filter the list:");
            float bx = x;
            if (sy > bd_y0 && sy < bd_y1) {
                bd_draw(fs, bx, sy, t, RGB(40, 80, 170));
                bx += text_width(fs, t) + 8 * u;
                static const char *names[4] = { "Arrivals", "Departures", "Both", "Off" };
                static const int dirs[4] = { LA_ARR, LA_DEP, LA_ARR | LA_DEP, 0 };
                for (int i = 0; i < 4; i++) {
                    float w = text_width(fs, names[i]) + 12 * u;
                    if (bx + w > bd_x1 - 8 * u) break;
                    int on = list_ap_dir == dirs[i] && (dirs[i] == 0 || seq(list_ap_id, airports[bd_pin].id));
                    fill_rect(FB, V.W, V.H, (int)bx, (int)(sy - 11 * u), (int)(bx + w), (int)(sy + 4 * u), on ? RGB(40, 80, 170) : RGB(222, 228, 240), 1);
                    draw_text(FB, V.W, V.H, fs, bx + 6 * u, sy, names[i], on ? RGB(255, 255, 255) : RGB(40, 80, 170), 1);
                    la_btn[la_nbtn][0] = bx; la_btn[la_nbtn][1] = sy - 11 * u; la_btn[la_nbtn][2] = bx + w; la_btn[la_nbtn][3] = sy + 4 * u; la_nbtn++;
                    bx += w + 4 * u;
                }
                {   /* the airport's own page: departure and arrival boards, surface map */
                    const char *nm = compact ? "Board" : "Board page";
                    float w = text_width(fs, nm) + 12 * u;
                    if (bx + 6 * u + w <= bd_x1 - 8 * u) {
                        bx += 6 * u;
                        fill_rect(FB, V.W, V.H, (int)bx, (int)(sy - 11 * u), (int)(bx + w), (int)(sy + 4 * u), RGB(200, 140, 20), 1);
                        draw_text(FB, V.W, V.H, fs, bx + 6 * u, sy, nm, RGB(255, 255, 255), 1);
                        bp_btn[0] = bx; bp_btn[1] = sy - 11 * u; bp_btn[2] = bx + w; bp_btn[3] = sy + 4 * u;
                        bx += w + 4 * u;
                    }
                }
                if (!compact && bx + 160 * u < bd_x1) draw_text(FB, V.W, V.H, fs, bx + 6 * u, sy, "Esc: all airports", RGB(90, 95, 110), 1);
            }
            t[0] = 0;
        }
        else sb_s(&b, compact ? "Tap a name to pin that airport" : "Type an airport code or name to choose one, or click a name to pin it");
        if (sy > bd_y0 && sy < bd_y1) bd_draw(fs, x, sy, t, col);
    }
    y += hdr - 8 * u;
    if (!na && mode == 2) {
        draw_text(FB, V.W, V.H, fn, x, y + 14 * u, have_rx ? "No airport near the receiver matches." : "No airport matches.", RGB(90, 95, 110), 1);
    } else if (!na) {
        const char *msg = !ap_ready ? (aero_state == 3 ? "aero.bin is not available" : "Loading airports...") : have_rx ? "None seen yet. Aircraft landing or taking off near" : "None seen yet. Aircraft landing or taking off";
        draw_text(FB, V.W, V.H, fn, x, y + 14 * u, msg, RGB(90, 95, 110), 1);
        if (ap_ready) draw_text(FB, V.W, V.H, fn, x, y + 30 * u, have_rx ? "the receiver show here, with the runway they used." : "show here, with the runway they used.", RGB(90, 95, 110), 1);
    }
    for (int k = 0; k < shown_ap; k++) {
        airport_t *a = &airports[aps[k]];
        /* runways in use: the most used arrival and departure runway ends */
        const char *ra = "", *rd = ""; int ba = 0, bdp = 0;
        for (int i = 0; i < apev_n; i++) {
            apev_t *e = &apevs[i];
            if (e->ap != aps[k] || e->t < t0 || e->t > t1) continue;
            int c = 0;
            for (int m = 0; m < apev_n; m++) { apev_t *f = &apevs[m]; if (f->ap == e->ap && f->kind == e->kind && f->rwy == e->rwy && f->end == e->end && f->t >= t0 && f->t <= t1) c++; }
            if (e->kind == 1 && c > ba) { ba = c; ra = ev_runway(e); }
            if (e->kind == 2 && c > bdp) { bdp = c; rd = ev_runway(e); }
        }
        if (bd_nhdr < BD_HDRS) { bd_hdr[bd_nhdr].ap = aps[k]; bd_hdr[bd_nhdr].y0 = y - 2 * u; bd_hdr[bd_nhdr].y1 = y + aph - 6 * u; bd_nhdr++; }
        if (y > bd_y0 && y < bd_y1) {
            fill_rect(FB, V.W, V.H, (int)(bd_x0 + u), (int)(y - 2 * u), (int)(bd_x1 - u), (int)(y + aph - 6 * u), aps[k] == bd_pin ? RGB(220, 230, 250) : RGB(232, 237, 247), 1);
            sb_init(&b, t, sizeof(t)); sb_s(&b, a->id); sb_s(&b, "  "); sb_s(&b, a->name);
            bd_draw(fb, x, y + 12 * u, t, RGB(25, 35, 70));
            sb_init(&b, t, sizeof(t));
            if (have_rx) { sb_f(&b, gc_dist_nm(rx_lat, rx_lon, a->lat, a->lon), 0); sb_s(&b, " nm   "); }
            sb_i(&b, narr[k]); sb_s(&b, " arrivals, "); sb_i(&b, ndep[k]); sb_s(&b, " departures");
            { int ng = 0; for (int i = 0; i < apev_n; i++) { apev_t *e = &apevs[i]; if (e->ap == aps[k] && e->kind == 3 && e->t >= t0 && e->t <= t1) ng++; }
              if (ng) { sb_s(&b, ", "); sb_i(&b, ng); sb_s(&b, ng == 1 ? " go-around" : " go-arounds"); } }
            { u16 tmp[16]; int ne = swim_expected(aps[k], t1, tmp, 16); if (ne) { sb_s(&b, ", "); sb_i(&b, ne); sb_s(&b, ne >= 16 ? "+ due" : " due"); } }
            if (ra[0] || rd[0]) {
                sb_s(&b, "   ");
                if (ra[0]) { sb_s(&b, "Landing "); sb_s(&b, ra); }
                if (rd[0]) { sb_s(&b, ra[0] ? ", taking off " : "Taking off "); sb_s(&b, rd); }
            }
            bd_draw(fs, x, y + 27 * u, t, RGB(70, 75, 95));
        }
        y += aph;
        y = faa_draw_delays(aps[k], x, y - 3 * u, atis_w) + 3 * u;
        y = swim_draw_atis(aps[k], per > 6, x, y - 3 * u, atis_w) + 3 * u;
        if (per > 6) { approach_scan(aps[k]); if (fin_ne) y = approach_draw(x, y - 10 * u, atis_w + 12 * u) + 6 * u; }
        /* its latest events, newest first (they are found aircraft by aircraft, not in time order) */
        static u16 ord[APEV_N]; int no = 0;
        for (int i = 0; i < apev_n; i++) {
            apev_t *e = &apevs[i];
            if (e->ap != aps[k] || e->t < t0 || e->t > t1) continue;
            int j = no++;
            while (j > 0 && apevs[ord[j - 1]].t < e->t) { ord[j] = ord[j - 1]; j--; }
            ord[j] = (u16)i;
        }
        int shown = 0;
        if (!no && mode) {
            if (y + bd_row_h > bd_y0 && y < bd_y1)
                draw_text(FB, V.W, V.H, fn, x, y + 12 * u, rp_on ? "No arrivals or departures in the hour before the replay time" : "No arrivals or departures seen in the last hour", RGB(90, 95, 110), 1);
            y += bd_row_h;
        }
        for (int i = 0; i < no && shown < per; i++) {
            apev_t *e = &apevs[ord[i]];
            shown++;
            if (y + bd_row_h > bd_y0 + 4 * u && y < bd_y1 - 4 * u) {
                const ac_t *ac = ac_find(e->addr);
                sb_init(&b, t, sizeof(t)); fmt_utc(&b, e->t * 1000, 0);
                draw_text(FB, V.W, V.H, fn, x, y + 12 * u, t, RGB(70, 75, 95), 1);
                draw_text(FB, V.W, V.H, fb, x + 70 * u, y + 12 * u, e->kind == 1 ? "ARR" : e->kind == 2 ? "DEP" : "G/A", e->kind == 1 ? RGB(30, 120, 60) : e->kind == 2 ? RGB(40, 80, 170) : RGB(200, 40, 180), 1);
                sb_init(&b, t, sizeof(t)); sb_s(&b, ac && ac->flight[0] ? ac->flight : e->flight);
                draw_text(FB, V.W, V.H, fb, x + 108 * u, y + 12 * u, t, RGB(25, 30, 45), 1);
                sb_init(&b, t, sizeof(t)); sb_s(&b, ac && ac->type[0] ? ac->type : e->type);
                draw_text(FB, V.W, V.H, fn, x + 190 * u, y + 12 * u, t, RGB(50, 55, 70), 1);
                sb_init(&b, t, sizeof(t));
                if (ev_runway(e)[0]) { sb_s(&b, "rwy "); sb_s(&b, ev_runway(e)); }
                draw_text(FB, V.W, V.H, fn, x + 240 * u, y + 12 * u, t, RGB(50, 55, 70), 1);
                if (e->src) draw_text(FB, V.W, V.H, font_pick(1, 9 * u), x + 299 * u, y + 11 * u, "FAA", RGB(150, 110, 20), 1);   /* reported by the FAA */
                {
                    /* the FAA flight plan's route only: the route lookup's guesses are not shown on the board */
                    const char *rt = swim_route(ac && ac->flight[0] ? ac->flight : e->flight);
                    if (rt[0]) bd_draw(fs, x + 330 * u, y + 12 * u, rt, RGB(60, 90, 150));
                }
                if (e->addr == selected_addr) fill_rect(FB, V.W, V.H, (int)(bd_x0 + u), (int)y, (int)(bd_x0 + 4 * u), (int)(y + bd_row_h), RGB(40, 80, 170), 1);
                if (bd_nrows < BD_ROWS) { bd_rows[bd_nrows].addr = e->addr; bd_rows[bd_nrows].y = y; bd_nrows++; }
            }
            y += bd_row_h;
        }
        if (per > 6) { y = swim_draw_expected(aps[k], t1, x, y, 12); y = swim_draw_cleared(aps[k], t1, x, y, 12); }
        y += 6 * u;
    }
}
static int board_inside(float x, float y) { return bd_x1 > 0 && x >= bd_x0 && x < bd_x1 && y >= bd_y0 && y < bd_y1; }
static void center_on(const ac_t *a);
static void board_click(float x, float y) {
    static const int dirs[4] = { LA_ARR, LA_DEP, LA_ARR | LA_DEP, 0 };
    if (bd_pin >= 0 && bp_btn[2] > 0 && x >= bp_btn[0] && x < bp_btn[2] && y >= bp_btn[1] && y < bp_btn[3]) {
        char t[48]; sb_t b; sb_init(&b, t, sizeof(t)); sb_s(&b, "board.html?airport="); sb_s(&b, airports[bd_pin].id);
        js_open(t, b.n);
        return;
    }
    if (bd_pin >= 0)
        for (int i = 0; i < la_nbtn; i++)   /* List: Arrivals / Departures / Both / Off */
            if (x >= la_btn[i][0] && x < la_btn[i][2] && y >= la_btn[i][1] && y < la_btn[i][3]) {
                list_ap_dir = dirs[i];
                if (dirs[i]) scpy(list_ap_id, airports[bd_pin].id, sizeof(list_ap_id)); else list_ap_id[0] = 0;
                settings_save();
                return;
            }
    for (int i = 0; i < bd_nhdr; i++)   /* an airport's heading: pin it, or unpin */
        if (y >= bd_hdr[i].y0 && y < bd_hdr[i].y1 && y >= bd_y0 && y < bd_y1) { board_pin(bd_hdr[i].ap == bd_pin ? -1 : bd_hdr[i].ap); return; }
    for (int i = 0; i < bd_nrows; i++)
        if (y >= bd_rows[i].y && y < bd_rows[i].y + bd_row_h) {
            ac_t *a = ac_find(bd_rows[i].addr);
            selected_addr = bd_rows[i].addr;
            if (a && a->has_pos) center_on(a);
            return;
        }
}

/* ---- range by altitude band from the positions held here ------------------------ */
static void bands_local(void) {
    if (band_server || !have_rx) return;
    double cl = cos_(rx_lat * PI / 180);
    for (int i = 0; i < rp_nid; i++) {
        rp_id *r = &rp_ids[i];
        for (u32 k = 0; k < r->n; k++) {
            const rp_pt *p = &r->p[k];
            if (p->alt == -2) continue;
            double lat = merc_lat(p->my), lon = merc_lon(p->mx);
            double dx = (lon - rx_lon) * cl, dy = lat - rx_lat;
            double d = gc_dist_nm(rx_lat, rx_lon, lat, lon);
            if (d > 450 || d < 1) continue;
            double brg = atan2_(dx, dy) * 180 / PI;
            if (brg < 0) brg += 360;
            int bin = (int)(brg / 2) % BAND_BINS, b = band_of(p->alt < 0 ? 0 : p->alt);
            if (d > band_nm[b][bin]) { band_nm[b][bin] = (float)d; band_lat[b][bin] = (float)lat; band_lon[b][bin] = (float)lon; }
        }
    }
}
