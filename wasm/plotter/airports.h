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
 * airport, with the runways in use. */

static float sb_x0;   /* sidebar.h */

typedef struct { u32 addr; char flight[10], type[8]; u16 ap, rwy; u8 kind, end; double t; } apev_t;   /* kind 1 arrival, 2 departure */
#define APEV_N 512
static apev_t apevs[APEV_N];
static int apev_n, apev_head;
static u32 *ap_near, nap_near;      /* airports within 300 nm of the receiver */
static u16 *ap_grid0, *ap_grid_n;   /* 0.25 degree cells over the 300 nm box: first index into ap_cell, count */
static u32 *ap_cell;
static double ap_glat0, ap_glon0;
static int ap_gw, ap_gh, ap_ready;
#define AP_CELL 0.25

static void airports_index(void) {
    if (ap_ready || aero_state != 2 || !have_rx || !nairport) return;
    ap_ready = 1;
    double dlat = 5.2, dlon = 5.2 / MAX(0.2, cos_(rx_lat * PI / 180));
    ap_glat0 = rx_lat - dlat; ap_glon0 = rx_lon - dlon;
    ap_gh = (int)(2 * dlat / AP_CELL) + 1; ap_gw = (int)(2 * dlon / AP_CELL) + 1;
    if (ap_gw > 400) ap_gw = 400;
    u32 cells = (u32)(ap_gw * ap_gh);
    ap_grid0 = xcalloc(cells * 2 * sizeof(u16)); ap_grid_n = ap_grid0 ? ap_grid0 + cells : 0;
    ap_near = xmalloc(nairport * 4);
    if (!ap_grid0 || !ap_near) return;
    for (u32 i = 0; i < nairport; i++) {
        airport_t *a = &airports[i];
        if (!a->nr || fabs_(a->lat - rx_lat) > dlat || fabs_(a->lon - rx_lon) > dlon) continue;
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
        if (e->addr == r->addr && e->ap == ap && e->kind == kind && fabs_(e->t - t) < 900) {
            if (kind == 1 && t > e->t) { e->t = t; e->rwy = rwy; e->end = end; }   /* arrivals: the latest (touchdown) */
            return;
        }
    }
    apev_t *e = &apevs[apev_head];
    e->addr = r->addr; scpy(e->flight, r->flight[0] ? r->flight : r->hex, sizeof(e->flight)); scpy(e->type, r->type, sizeof(e->type));
    e->ap = ap; e->rwy = rwy; e->end = end; e->kind = kind; e->t = t;
    apev_head = (apev_head + 1) % APEV_N;
    if (apev_n < APEV_N) apev_n++;
}

/* is point k of r an arrival or a departure at a nearby airport? */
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
    float rate = p->alt >= 0 && q->alt >= 0 ? (p->alt - q->alt) / dt * 60 : 0;   /* ft/min */
    int landing = q->alt >= 0 && p->alt == -1, liftoff = q->alt == -1 && p->alt >= 0;
    int cx0 = (int)((lon - ap_glon0) / AP_CELL), cy0 = (int)((lat - ap_glat0) / AP_CELL);
    for (int cy = cy0 - 1; cy <= cy0 + 1; cy++)
        for (int cx = cx0 - 1; cx <= cx0 + 1; cx++) {
            if (cx < 0 || cy < 0 || cx >= ap_gw || cy >= ap_gh) continue;
            u32 c = (u32)(cy * ap_gw + cx);
            for (u32 m = 0; m < ap_grid_n[c]; m++) {
                u32 ai = ap_cell[ap_grid0[c] + m];
                airport_t *a = &airports[ai];
                double ax = (lon - a->lon) * 60 * cl, ay = (lat - a->lat) * 60;
                if (ax * ax + ay * ay > 7.0 * 7.0) continue;
                float agl = p->alt < 0 ? 0 : p->alt - a->elev;
                if (agl > 2200 || agl < -300) continue;
                for (u32 w = 0; w < a->nr; w++) {
                    rwy_t *rw = &rwys[ap_rwys[a->r0 + w]];
                    double ex = (rw->lon2 - rw->lon1) * 60 * cl, ey = (rw->lat2 - rw->lat1) * 60, len = sqrt_(ex * ex + ey * ey);
                    if (len < 0.1) continue;
                    ex /= len; ey /= len;
                    for (int end = 0; end < 2; end++) {   /* end 0: threshold 1, heading towards end 2 */
                        double ux = end ? -ex : ex, uy = end ? -ey : ey;
                        if (vx * ux + vy * uy < 0.906) continue;   /* track within 25 degrees */
                        double tx = (lon - (end ? rw->lon2 : rw->lon1)) * 60 * cl, ty = (lat - (end ? rw->lat2 : rw->lat1)) * 60;
                        double along = tx * ux + ty * uy, lat_off = fabs_(tx * uy - ty * ux);
                        if (lat_off > 0.6) continue;
                        if ((rate < -150 || landing) && along > -3.5 && along < len && agl < 1100)
                            apev_add(r, (u16)ai, (u16)ap_rwys[a->r0 + w], (u8)end, 1, rp_base + p->t);
                        else if ((rate > 150 || liftoff) && along > -0.3 && along < len + 3 && agl < 1600)
                            apev_add(r, (u16)ai, (u16)ap_rwys[a->r0 + w], (u8)end, 2, rp_base + p->t);
                    }
                }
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

static void board_layout(float h) {
    float u = V.dpr, w = MIN(470 * u, V.W - 20 * u);
    bd_x1 = V.W - 10 * u; bd_x0 = bd_x1 - w;
    if (show_list > 0 && !compact && sb_x0 - 8 * u > w + 10 * u) { bd_x1 = sb_x0 - 8 * u; bd_x0 = bd_x1 - w; }
    bd_y0 = toolbar_y1 + 10 * u;
    float avail = V.H - 40 * u - bd_y0;
    bd_scroll_max = MAX(0, h - avail);
    bd_scroll = CLAMP(bd_scroll, 0, bd_scroll_max);
    bd_y1 = bd_y0 + MIN(h, avail);
}

static void draw_board(void) {
    bd_x1 = 0; bd_nrows = 0;
    if (!show_board) return;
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
        cnt[k]++; if (e->kind == 1) narr[k]++; else ndep[k]++;
    }
    for (int i = 1; i < na; i++) for (int j = i; j > 0 && cnt[j] > cnt[j - 1]; j--) {
        u16 ta = aps[j]; aps[j] = aps[j - 1]; aps[j - 1] = ta;
        int tc = cnt[j]; cnt[j] = cnt[j - 1]; cnt[j - 1] = tc;
        tc = narr[j]; narr[j] = narr[j - 1]; narr[j - 1] = tc;
        tc = ndep[j]; ndep[j] = ndep[j - 1]; ndep[j - 1] = tc;
    }
    int fh = font_pick(1, 13 * u), fb = font_pick(1, 12 * u), fn = font_pick(0, 12 * u), fs = font_pick(0, 11 * u);
    bd_row_h = 17 * u;
    float hdr = 30 * u, aph = 38 * u;
    int shown_ap = MIN(na, 12), per = 6;
    float h = hdr + 8 * u;
    for (int k = 0; k < shown_ap; k++) h += aph + MIN(cnt[k], per) * bd_row_h + 6 * u;
    if (!na) h += 60 * u;
    board_layout(h);
    panel(bd_x0, bd_y0, bd_x1, bd_y1);
    float x = bd_x0 + 12 * u, y = bd_y0 + 20 * u - bd_scroll;
    char t[160]; sb_t b;
    sb_init(&b, t, sizeof(t)); sb_s(&b, "Arrivals and departures, last hour");
    if (rp_on) { sb_s(&b, " to "); fmt_utc(&b, rp_t * 1000, 0); }
    if (y > bd_y0) draw_text(FB, V.W, V.H, fh, x, y, t, RGB(25, 35, 70), 1);
    y += hdr - 8 * u;
    if (!na) {
        const char *msg = !ap_ready ? (aero_state == 3 ? "aero.bin is not available" : "Loading airports...") : "None seen yet. Aircraft landing or taking off near";
        draw_text(FB, V.W, V.H, fn, x, y + 14 * u, msg, RGB(90, 95, 110), 1);
        if (ap_ready) draw_text(FB, V.W, V.H, fn, x, y + 30 * u, "the receiver show here, with the runway they used.", RGB(90, 95, 110), 1);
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
        if (y > bd_y0 && y < bd_y1) {
            fill_rect(FB, V.W, V.H, (int)(bd_x0 + u), (int)(y - 2 * u), (int)(bd_x1 - u), (int)(y + aph - 6 * u), RGB(232, 237, 247), 1);
            sb_init(&b, t, sizeof(t)); sb_s(&b, a->id); sb_s(&b, "  "); sb_s(&b, a->name);
            draw_text(FB, V.W, V.H, fb, x, y + 12 * u, t, RGB(25, 35, 70), 1);
            sb_init(&b, t, sizeof(t)); sb_i(&b, narr[k]); sb_s(&b, " arrivals, "); sb_i(&b, ndep[k]); sb_s(&b, " departures");
            if (ra[0] || rd[0]) {
                sb_s(&b, "   Runways in use:");
                if (ra[0]) { sb_s(&b, " landing "); sb_s(&b, ra); }
                if (rd[0]) { sb_s(&b, ra[0] ? ", taking off " : " taking off "); sb_s(&b, rd); }
            }
            draw_text(FB, V.W, V.H, fs, x, y + 27 * u, t, RGB(70, 75, 95), 1);
        }
        y += aph;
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
        for (int i = 0; i < no && shown < per; i++) {
            apev_t *e = &apevs[ord[i]];
            shown++;
            if (y + bd_row_h > bd_y0 + 4 * u && y < bd_y1 - 4 * u) {
                const ac_t *ac = ac_find(e->addr);
                sb_init(&b, t, sizeof(t)); fmt_utc(&b, e->t * 1000, 0);
                draw_text(FB, V.W, V.H, fn, x, y + 12 * u, t, RGB(70, 75, 95), 1);
                draw_text(FB, V.W, V.H, fb, x + 70 * u, y + 12 * u, e->kind == 1 ? "ARR" : "DEP", e->kind == 1 ? RGB(30, 120, 60) : RGB(40, 80, 170), 1);
                sb_init(&b, t, sizeof(t)); sb_s(&b, ac && ac->flight[0] ? ac->flight : e->flight);
                draw_text(FB, V.W, V.H, fb, x + 108 * u, y + 12 * u, t, RGB(25, 30, 45), 1);
                sb_init(&b, t, sizeof(t)); sb_s(&b, ac && ac->type[0] ? ac->type : e->type);
                draw_text(FB, V.W, V.H, fn, x + 190 * u, y + 12 * u, t, RGB(50, 55, 70), 1);
                sb_init(&b, t, sizeof(t)); sb_s(&b, "rwy "); sb_s(&b, ev_runway(e));
                draw_text(FB, V.W, V.H, fn, x + 240 * u, y + 12 * u, t, RGB(50, 55, 70), 1);
                if (ac) {
                    const char *rt = route_of(ac);
                    if (rt[0]) draw_text(FB, V.W, V.H, fs, x + 305 * u, y + 12 * u, rt, RGB(60, 90, 150), 1);
                }
                if (e->addr == selected_addr) fill_rect(FB, V.W, V.H, (int)(bd_x0 + u), (int)y, (int)(bd_x0 + 4 * u), (int)(y + bd_row_h), RGB(40, 80, 170), 1);
                if (bd_nrows < BD_ROWS) { bd_rows[bd_nrows].addr = e->addr; bd_rows[bd_nrows].y = y; bd_nrows++; }
            }
            y += bd_row_h;
        }
        y += 6 * u;
    }
}
static int board_inside(float x, float y) { return bd_x1 > 0 && x >= bd_x0 && x < bd_x1 && y >= bd_y0 && y < bd_y1; }
static void center_on(const ac_t *a);
static void board_click(float y) {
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
