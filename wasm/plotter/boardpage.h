/* The airport board page (html/board.html).
 *
 * That page runs this module with embed=1: the map only, with no toolbar,
 * list, panels or board (just the zoom buttons), as the surface map of the
 * chosen airport. Its departure and arrival boards are HTML, made from what
 * this module works out and exports here:
 *
 *   q_buf()          a small buffer the page writes a query into
 *   board_json(n)    the airport whose code is in q_buf (n bytes): JSON with
 *                    the airport and its runways, the arrivals, departures
 *                    and go-arounds seen (from positions, and reported by the
 *                    FAA), the aircraft lined up on final for each runway,
 *                    and the aircraft near it or flying to or from it, with
 *                    what the aircraft database says about them
 *   ap_names(n)      the airports whose codes are in q_buf, separated by
 *                    spaces: {"KOKC":["Will Rogers World",35.39,-97.6],...}
 *   select_hex(n, c) select the aircraft whose hex code is in q_buf (empty:
 *                    none); c 1 also centres the map on it
 *
 * The aircraft list takes in, as source "FAA", what the FAA's surface radar
 * sees at the airport and this receiver does not hear (surface.h).
 *   view_to(lat, lon, zoom)
 *
 * The page can also show the airport at an earlier time:
 *
 *   replay_at(t)     show the map, and answer board_json, as of Unix time t
 *   replay_feed(p,n) positions for it: a history chunk (chunks/chunk_<ms>.gz,
 *                    unpacked) in a buffer from alloc(); returns how many are held
 *   replay_clear()   forget them all
 *
 * board_json then lists the movements up to 5 hours after t as well.
 *
 * The page hears which aircraft is selected on the map through the page
 * import, kind 3, with its hex code (empty when none). */

static char qbuf[256];
static char bj_out[96 * 1024];
static u32 embed_sel_last = 0xffffffffu;

EXPORT(replay_at)
void replay_at(double t) {
    if (!(t > 0)) return;
    rp_page = rp_on = 1; rp_playing = 0;   /* the page moves the clock */
    rp_t = t; rp_tick_ms = now_ms;
    overlay_dirty = 1;
}
EXPORT(replay_feed)
u32 replay_feed(char *buf, u32 len) {
    if (buf) { if (rp_page) hist_chunk(buf, len); xfree(buf); }
    return rp_total;
}
EXPORT(replay_clear)
void replay_clear(void) { if (rp_page) rp_clear(); }

EXPORT(q_buf)
char *q_buf(void) { return qbuf; }

static void qbuf_end(u32 n) { if (n >= sizeof(qbuf)) n = sizeof(qbuf) - 1; qbuf[n] = 0; }

/* a JSON string */
static void sb_js(sb_t *b, const char *s) {
    sb_c(b, '"');
    for (; *s; s++) {
        u8 c = (u8)*s;
        if (c == '"' || c == '\\') { sb_c(b, '\\'); sb_c(b, (char)c); }
        else if (c < 32) sb_c(b, ' ');
        else if (c < 128) sb_c(b, (char)c);
    }
    sb_c(b, '"');
}
static void sb_jf(sb_t *b, double v, int dec) { if (v != v) sb_s(b, "null"); else sb_f(b, v, dec); }

/* the busiest airports near the receiver in the last two hours, for the airport picker */
static void bj_busy(sb_t *b, double t1) {
    static u16 aps[64]; static int na_[64], nd_[64];
    int na = 0;
    for (int i = 0; i < apev_n; i++) {
        const apev_t *e = &apevs[i];
        if (e->t < t1 - 7200 || e->t > t1 + 60 || e->ap >= nairport || e->kind == 3) continue;
        int k = 0;
        while (k < na && aps[k] != e->ap) k++;
        if (k == na) { if (na == 64) continue; aps[na] = e->ap; na_[na] = nd_[na] = 0; na++; }
        if (e->kind == 1) na_[k]++; else nd_[k]++;
    }
    for (int i = 1; i < na; i++) for (int j = i; j > 0 && na_[j] + nd_[j] > na_[j - 1] + nd_[j - 1]; j--) {
        u16 ta = aps[j]; aps[j] = aps[j - 1]; aps[j - 1] = ta;
        int tc = na_[j]; na_[j] = na_[j - 1]; na_[j - 1] = tc;
        tc = nd_[j]; nd_[j] = nd_[j - 1]; nd_[j - 1] = tc;
    }
    sb_s(b, ",\"busy\":[");
    for (int k = 0; k < na && k < 24; k++) {
        const airport_t *a = &airports[aps[k]];
        if (k) sb_c(b, ',');
        sb_c(b, '['); sb_js(b, a->id); sb_c(b, ','); sb_js(b, a->name); sb_c(b, ',');
        sb_f(b, have_rx ? gc_dist_nm(rx_lat, rx_lon, a->lat, a->lon) : 0, 0); sb_c(b, ',');
        sb_i(b, na_[k]); sb_c(b, ','); sb_i(b, nd_[k]); sb_c(b, ']');
    }
    sb_c(b, ']');
}

static void board_write(void);

EXPORT(board_json)
const char *board_json(u32 n) {
    qbuf_end(n);
    if (rp_on) rp_build(now_ms);   /* also in a tab in the background, which draws nothing */
    view_begin();
    board_write();
    view_end();
    return bj_out;
}
static void board_write(void) {
    sb_t b; sb_init(&b, bj_out, sizeof(bj_out));
    double t1 = rp_on ? rp_t : json_now > 0 ? json_now : 0;
    sb_s(&b, "{\"now\":"); sb_f(&b, t1, 1);
    sb_s(&b, ",\"ready\":"); sb_i(&b, ap_ready ? 1 : aero_state == 3 ? -1 : 0);
    if (have_rx) { sb_s(&b, ",\"rx\":["); sb_f(&b, rx_lat, 5); sb_c(&b, ','); sb_f(&b, rx_lon, 5); sb_c(&b, ']'); }
    if (ap_ready) bj_busy(&b, t1);
    int ai = ap_ready ? airport_by_id(qbuf) : -1;
    if (ai < 0) { sb_c(&b, '}'); return; }
    const airport_t *a = &airports[ai];
    double cl = cos_(a->lat * PI / 180);
    sb_s(&b, ",\"ap\":{\"id\":"); sb_js(&b, a->id); sb_s(&b, ",\"name\":"); sb_js(&b, a->name);
    sb_s(&b, ",\"lat\":"); sb_f(&b, a->lat, 6); sb_s(&b, ",\"lon\":"); sb_f(&b, a->lon, 6); sb_s(&b, ",\"elev\":"); sb_i(&b, a->elev);
    if (have_rx) { sb_s(&b, ",\"dist\":"); sb_f(&b, gc_dist_nm(rx_lat, rx_lon, a->lat, a->lon), 1); sb_s(&b, ",\"brg\":"); sb_f(&b, gc_bearing(rx_lat, rx_lon, a->lat, a->lon), 0); }
    sb_s(&b, ",\"rw\":[");
    for (u32 w = 0; w < a->nr; w++) {
        const rwy_t *rw = &rwys[ap_rwys[a->r0 + w]];
        if (w) sb_c(&b, ',');
        sb_c(&b, '['); sb_js(&b, rw->e1); sb_c(&b, ','); sb_js(&b, rw->e2); sb_c(&b, ',');
        sb_f(&b, rw->lat1, 6); sb_c(&b, ','); sb_f(&b, rw->lon1, 6); sb_c(&b, ','); sb_f(&b, rw->lat2, 6); sb_c(&b, ','); sb_f(&b, rw->lon2, 6); sb_c(&b, ',');
        sb_i(&b, rw->lft); sb_c(&b, ','); sb_i(&b, rw->wft); sb_c(&b, ']');
    }
    sb_s(&b, "]}");
    /* movements in the last six hours, oldest first */
    sb_s(&b, ",\"ev\":[");
    {
        static u16 ord[APEV_N]; int no = 0;
        for (int i = 0; i < apev_n; i++) {
            const apev_t *e = &apevs[i];
            if (e->ap != ai || e->t < t1 - 6 * 3600 || e->t > t1 + (rp_on ? 5 * 3600 : 60)) continue;
            int j = no++;
            while (j > 0 && apevs[ord[j - 1]].t > e->t) { ord[j] = ord[j - 1]; j--; }
            ord[j] = (u16)i;
        }
        for (int i = 0; i < no; i++) {
            const apev_t *e = &apevs[ord[i]];
            const ac_t *c = e->addr ? ac_find(e->addr) : 0;
            /* its callsign: as it was then (it may have flown on since under another) */
            const rp_id *r = e->addr && !e->src ? rp_find(e->addr) : 0;
            const char *cs = r && r->ncs ? rp_flight_at(r, (float)(e->t - rp_base)) : e->flight[0] ? e->flight : c ? c->flight : "";
            char hx[8] = ""; if (e->addr) { sb_t h; sb_init(&h, hx, sizeof(hx)); for (int s = 20; s >= 0; s -= 4) sb_c(&h, "0123456789abcdef"[(e->addr >> s) & 15]); }
            if (i) sb_c(&b, ',');
            sb_c(&b, '['); sb_i(&b, e->kind); sb_c(&b, ','); sb_js(&b, cs); sb_c(&b, ',');
            sb_js(&b, c ? c->hex : hx); sb_c(&b, ','); sb_js(&b, c && c->type[0] ? c->type : e->type); sb_c(&b, ',');
            sb_js(&b, ev_runway(e)); sb_c(&b, ','); sb_f(&b, e->t, 0); sb_c(&b, ','); sb_i(&b, e->src); sb_c(&b, ']');
        }
    }
    sb_c(&b, ']');
    /* lined up on final */
    approach_scan_n((u32)ai, FIN_ENDS);
    sb_s(&b, ",\"fin\":[");
    for (int k = 0; k < fin_ne; k++) {
        if (k) sb_c(&b, ',');
        sb_c(&b, '['); sb_js(&b, rwy_end_name(fin_e[k].rwy, fin_e[k].end)); sb_s(&b, ",[");
        for (int i = 0; i < fin_e[k].n; i++) {
            const ac_t *c = ac_find(fin_e[k].ac[i].addr);
            if (i) sb_c(&b, ',');
            sb_c(&b, '['); sb_js(&b, c ? c->hex : ""); sb_c(&b, ','); sb_f(&b, fin_e[k].ac[i].d, 2); sb_c(&b, ','); sb_f(&b, fin_e[k].ac[i].gs, 0); sb_c(&b, ']');
        }
        sb_s(&b, "]]");
    }
    sb_c(&b, ']');
    /* aircraft within 60 nm, or flying to or from it by their flight plan or route */
    sb_s(&b, ",\"ac\":[");
    int first = 1;
    for (int i = 0; i < nac; i++) {
        const ac_t *c = &acs[i];
        if (c->stale && !c->has_pos) continue;
        double d = c->has_pos ? gc_dist_nm(a->lat, a->lon, c->lat, c->lon) : -1;
        int dir = ac_airport_dir(c, a->id);
        if (!dir && (d < 0 || d > 60)) continue;
        if (b.n > sizeof(bj_out) - 800) break;
        if (!first) sb_c(&b, ',');
        first = 0;
        double ex = c->has_pos ? (c->lon - a->lon) * 60 * cl : 0, ey = c->has_pos ? (c->lat - a->lat) * 60 : 0;
        sb_c(&b, '['); sb_js(&b, c->hex); sb_c(&b, ','); sb_js(&b, c->flight); sb_c(&b, ','); sb_js(&b, c->reg); sb_c(&b, ',');
        sb_js(&b, c->type); sb_c(&b, ','); sb_js(&b, c->type_long); sb_c(&b, ',');
        if (c->has_pos) { sb_f(&b, c->lat, 5); sb_c(&b, ','); sb_f(&b, c->lon, 5); } else sb_s(&b, "null,null");
        sb_c(&b, ',');
        if (c->ground) sb_s(&b, "\"ground\""); else if (c->has_alt) sb_f(&b, c->alt, 0); else sb_s(&b, "null");
        sb_c(&b, ','); if (c->has_gs) sb_f(&b, c->gs, 0); else sb_s(&b, "null");
        sb_c(&b, ','); if (c->has_track) sb_f(&b, c->track, 0); else sb_s(&b, "null");
        sb_c(&b, ','); if (c->has_rate) sb_f(&b, c->rate, 0); else sb_s(&b, "null");
        sb_c(&b, ','); sb_i(&b, dir);
        sb_c(&b, ','); sb_js(&b, c->squawk);
        sb_c(&b, ','); sb_js(&b, route_of(c));
        sb_c(&b, ','); sb_i(&b, ac_emergency(c));
        sb_c(&b, ','); sb_js(&b, c->cat);
        sb_c(&b, ','); sb_f(&b, (now_ms - c->seen_ms) / 1000, 0);
        sb_c(&b, ','); sb_jf(&b, d, 2);
        sb_c(&b, ','); sb_f(&b, ex, 3); sb_c(&b, ','); sb_f(&b, ey, 3);   /* nm east and north of the airport */
        sb_c(&b, ','); sb_js(&b, c->desc);
        sb_c(&b, ','); sb_i(&b, c->military);
        sb_c(&b, ','); sb_js(&b, c->mlat ? "mlat" : c->tisb ? "tisb" : c->src);
        sb_c(&b, ']');
    }
    /* and those the FAA's surface radar sees here that this receiver does not */
    for (int i = 0; i < srf_n && !rp_on && now_ms - srf_loaded_ms < 60000; i++) {
        const srf_t *g = &srfs[i];
        if (!same_ap(g->ap, slen(g->ap), a->id) || srf_local(g, 0)) continue;   /* listed above */
        if (b.n > sizeof(bj_out) - 800) break;
        double lat, lon; srf_pos(g, &lat, &lon);
        int dir = (same_ap(g->to, slen(g->to), a->id) ? LA_ARR : 0) | (same_ap(g->from, slen(g->from), a->id) ? LA_DEP : 0);
        char route[16]; sb_t r; sb_init(&r, route, sizeof(route));
        if (g->from[0] || g->to[0]) { sb_s(&r, g->from[0] ? g->from : "?"); sb_s(&r, " - "); sb_s(&r, g->to[0] ? g->to : "?"); }
        if (!first) sb_c(&b, ',');
        first = 0;
        sb_c(&b, '['); sb_js(&b, g->hex); sb_c(&b, ','); sb_js(&b, g->flight); sb_s(&b, ",\"\","); sb_js(&b, g->type); sb_s(&b, ",\"\",");
        sb_f(&b, lat, 5); sb_c(&b, ','); sb_f(&b, lon, 5); sb_c(&b, ',');
        if (!g->air) sb_s(&b, "\"ground\""); else if (g->has_alt) sb_f(&b, g->alt, 0); else sb_s(&b, "null");
        sb_c(&b, ','); if (g->has_spd) sb_f(&b, g->spd, 0); else sb_s(&b, "null");
        sb_c(&b, ','); if (g->has_hdg) sb_f(&b, g->hdg, 0); else sb_s(&b, "null");
        sb_s(&b, ",null,"); sb_i(&b, dir); sb_s(&b, ",\"\","); sb_js(&b, route); sb_s(&b, ",0,\"\",");
        sb_f(&b, (now_ms - srf_loaded_ms) / 1000 + g->age, 0);
        sb_c(&b, ','); sb_f(&b, gc_dist_nm(a->lat, a->lon, lat, lon), 2);
        sb_c(&b, ','); sb_f(&b, (lon - a->lon) * 60 * cl, 3); sb_c(&b, ','); sb_f(&b, (lat - a->lat) * 60, 3);
        sb_s(&b, ",\"\",0,\"FAA\"]");
    }
    sb_s(&b, "]}");
}

EXPORT(ap_names)
const char *ap_names(u32 n) {
    qbuf_end(n);
    sb_t b; sb_init(&b, bj_out, sizeof(bj_out));
    sb_c(&b, '{');
    int first = 1;
    char *p = qbuf;
    while (*p) {
        while (*p == ' ') p++;
        char id[10]; int k = 0;
        while (*p && *p != ' ') { if (k < 9) id[k++] = *p; p++; }
        id[k] = 0;
        if (!k) break;
        int ai = ap_ready ? airport_by_id(id) : -1;
        if (ai < 0) continue;
        const airport_t *a = &airports[ai];
        if (!first) sb_c(&b, ',');
        first = 0;
        sb_js(&b, id); sb_s(&b, ":["); sb_js(&b, a->name); sb_c(&b, ','); sb_f(&b, a->lat, 4); sb_c(&b, ','); sb_f(&b, a->lon, 4); sb_c(&b, ']');
    }
    sb_c(&b, '}');
    return bj_out;
}

EXPORT(select_hex)
void select_hex(u32 n, int centre) {
    qbuf_end(n);
    if (!qbuf[0]) { selected_addr = 0; overlay_dirty = 1; return; }
    int non; u32 addr = parse_hex(qbuf, &non) | (non ? NONICAO : 0);
    view_begin();   /* the replay's aircraft while it is on */
    const ac_t *a = ac_find(addr);
    int found = a != 0, pos = a && a->has_pos;
    double mx = pos ? a->mx : 0, my = pos ? a->my : 0;
    view_end();
    if (!found) {   /* one only the FAA's surface radar sees: ringed on the map */
        for (int i = 0; i < srf_n; i++) if (srfs[i].addr == addr) { selected_addr = embed_sel_last = addr; overlay_dirty = 1; break; }
        return;
    }
    selected_addr = addr;
    embed_sel_last = addr;   /* the page asked: no need to tell it */
    if (centre && pos) { V.cx = mx; V.cy = my; view_update(); base_dirty = 1; }
    overlay_dirty = 1;
}

EXPORT(view_to)
void view_to(double lat, double lon, double zoom) {
    if (lat < -85 || lat > 85 || lon < -180 || lon > 180) return;
    V.cx = merc_x(lon); V.cy = merc_y(lat);
    if (zoom > 0) V.z = CLAMP(zoom, 2, 18);
    view_update();
    base_dirty = 1;
}

/* tell the board page when a click on the map selects another aircraft */
static void embed_report(void) {
    if (!embed || selected_addr == embed_sel_last) return;
    embed_sel_last = selected_addr;
    view_begin();
    const ac_t *a = selected_addr ? ac_find(selected_addr) : 0;
    const char *h = a ? a->hex : "";
    js_page(3, h, slen(h));
    view_end();
}
