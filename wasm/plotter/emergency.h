/* Unusual flying, and help for an aircraft in an emergency.
 *
 * Off its route: with an FAA flight plan (swim.h), an aircraft more than 40 nm
 * from the line of its filed route (worked out by the wasm1090-extras service
 * from the route placed on the map: flights.json gives the distance), and more
 * than 40 nm from both ends of it (vectors and approaches are not flagged).
 * Without a placed route: more than 60 nm (or 15% of the route's length, if
 * more) to the side of the great circle from its origin to its destination, or
 * more than 40 nm beyond its destination, and more than 40 nm from both
 * airports. Diversions are shown as such instead.
 *
 * Low, far from an airport: a large aircraft (category A3 to A5, or medium or
 * heavy wake class) below 5,000 ft descending at 500 ft/min or more, with no
 * airport with a runway of 5,000 ft or longer within 20 nm.
 *
 * An aircraft in an emergency (squawk 7500, 7600, 7700, or an emergency
 * status) gets a dashed red line on the map to the nearest airport with a long
 * enough runway (5,000 ft for large aircraft, 3,000 ft for others), and its
 * details list the three nearest with their distance, bearing and longest
 * runway, and the FAA flight plan's route.
 *
 * Both flags are worked out from live positions, not during replay. */

/* the longest runway at an airport, in feet */
static int ap_longest(const airport_t *a) {
    int m = 0;
    for (u32 w = 0; w < a->nr; w++) m = MAX(m, rwys[ap_rwys[a->r0 + w]].lft);
    return m;
}

static int ac_large(const ac_t *a) {
    return (a->cat[0] == 'A' && a->cat[1] >= '3' && a->cat[1] <= '5') || a->wtc[0] == 'M' || a->wtc[0] == 'H';
}

/* nm to the side of the great circle a-b (signed), and nm along it from a */
static void cross_track(double lat, double lon, double alat, double alon, double blat, double blon, double *xt, double *at) {
    double d13 = gc_dist_nm(alat, alon, lat, lon) / 3440.065, t13 = gc_bearing(alat, alon, lat, lon) * PI / 180, t12 = gc_bearing(alat, alon, blat, blon) * PI / 180;
    double x = asin_(sin_(d13) * sin_(t13 - t12));
    double c = cos_(x);
    double r = CLAMP(cos_(d13) / (c > 1e-9 ? c : 1), -1, 1), a = atan2_(sqrt_(MAX(0, 1 - r * r)), r);
    if (cos_(t13 - t12) < 0) a = -a;
    *xt = x * 3440.065; *at = a * 3440.065;
}

/* how far off its filed route the aircraft is, in nm, or 0 */
static double off_route_nm(const ac_t *a) {
    if (!swf_count || !a->flight[0] || !a->has_pos || a->ground || rp_on) return 0;
    const swf_t *f = swf_find(a->flight, 0);
    if (!f || f->div[0] || f->arr_act) return 0;
    if (f->off >= 0) return f->off > 40 ? f->off : 0;   /* from the filed route itself (the service) */
    if (f->fa < 0 || f->ta < 0 || f->fa == f->ta) return 0;
    const airport_t *o = &airports[f->fa], *d = &airports[f->ta];
    double len = gc_dist_nm(o->lat, o->lon, d->lat, d->lon);
    if (len < 60 || gc_dist_nm(a->lat, a->lon, o->lat, o->lon) < 40 || gc_dist_nm(a->lat, a->lon, d->lat, d->lon) < 40) return 0;
    double xt, at;
    cross_track(a->lat, a->lon, o->lat, o->lon, d->lat, d->lon, &xt, &at);
    double lim = MAX(60, 0.15 * len), off = fabs_(xt);
    if (at > len + 40) off = MAX(off, at - len);
    if (at < -40) off = MAX(off, -at);
    return off > lim || at > len + 40 || at < -40 ? off : 0;
}

/* is there an airport with a runway of at least ft feet within nm of the point? (ap_near grid, airports.h) */
static int long_runway_within(double lat, double lon, double nm, int ft) {
    if (!ap_ready || !ap_cell) return 1;   /* not known yet: do not flag */
    int cx0 = (int)((lon - ap_glon0) / AP_CELL), cy0 = (int)((lat - ap_glat0) / AP_CELL);
    int ry = (int)(nm / 60 / AP_CELL) + 1, rx = (int)(nm / 60 / AP_CELL / MAX(0.2, cos_(lat * PI / 180))) + 1;
    if (cx0 < -rx || cy0 < -ry || cx0 >= ap_gw + rx || cy0 >= ap_gh + ry) return 1;   /* outside the area covered */
    for (int cy = cy0 - ry; cy <= cy0 + ry; cy++)
        for (int cx = cx0 - rx; cx <= cx0 + rx; cx++) {
            if (cx < 0 || cy < 0 || cx >= ap_gw || cy >= ap_gh) continue;
            u32 c = (u32)(cy * ap_gw + cx);
            for (u32 m = 0; m < ap_grid_n[c]; m++) {
                const airport_t *ap = &airports[ap_cell[ap_grid0[c] + m]];
                if (ap_longest(ap) >= ft && gc_dist_nm(lat, lon, ap->lat, ap->lon) <= nm) return 1;
            }
        }
    return 0;
}

static int low_far(const ac_t *a) {
    if (rp_on || !a->has_pos || !a->has_alt || a->ground || !a->has_rate || !ac_large(a)) return 0;
    if (a->alt >= 5000 || a->alt < 0 || a->rate > -500) return 0;
    return !long_runway_within(a->lat, a->lon, 20, 5000);
}

/* the nearest airports an aircraft in an emergency could use, nearest first */
#define EM_N 3
static int em_ai[EM_N]; static float em_d[EM_N];
static int emerg_nearest(const ac_t *a) {
    if (!ap_ready || !a->has_pos) return 0;
    int need = ac_large(a) ? 5000 : 3000, n = 0;
    for (u32 k = 0; k < nap_near; k++) {
        const airport_t *ap = &airports[ap_near[k]];
        if (fabs_(ap->lat - a->lat) > 3) continue;
        float d = (float)gc_dist_nm(a->lat, a->lon, ap->lat, ap->lon);
        if (n == EM_N && d >= em_d[EM_N - 1]) continue;
        if (ap_longest(ap) < need) continue;
        int j = n < EM_N ? n++ : EM_N - 1;
        while (j > 0 && em_d[j - 1] > d) { em_d[j] = em_d[j - 1]; em_ai[j] = em_ai[j - 1]; j--; }
        em_d[j] = d; em_ai[j] = (int)ap_near[k];
    }
    return n;
}

/* the map: a dashed red line from each aircraft in an emergency to the nearest airport it could use */
static void emerg_draw(void) {
    float u = V.dpr;
    int f = font_pick(1, 11 * u);
    for (int i = 0; i < nac; i++) {
        const ac_t *a = &acs[i];
        if (!ac_emergency(a) || !a->has_pos || a->ground || !emerg_nearest(a)) continue;
        const airport_t *ap = &airports[em_ai[0]];
        float x1 = (float)((merc_x(a->lon) - V.vx0) * V.scale), y1 = (float)((merc_y(a->lat) - V.vy0) * V.scale);
        float x2 = (float)((merc_x(ap->lon) - V.vx0) * V.scale), y2 = (float)((merc_y(ap->lat) - V.vy0) * V.scale);
        float pts[4] = { x1, y1, x2, y2 };
        acc_dashed(&ACC, pts, 2, 2 * u, 7 * u, 5 * u); acc_fill(&ACC, FB, RGB(225, 20, 20), 0.9f);
        acc_disc(&ACC, x2, y2, 5 * u, 16); acc_fill(&ACC, FB, RGB(225, 20, 20), 0.9f);
        char t[40]; sb_t b; sb_init(&b, t, sizeof(t));
        sb_s(&b, ap->id); sb_c(&b, ' '); sb_f(&b, em_d[0], 0); sb_s(&b, " nm");
        draw_text_halo(FB, V.W, V.H, f, x2 + 8 * u, y2 + 4 * u, t, RGB(200, 20, 20), RGB(255, 255, 255), 1.3f * u);
    }
}

/* line i of the emergency help for the info panel; 0 when there are no more */
static int emerg_text(const ac_t *a, int i, sb_t *b) {
    if (!ac_emergency(a)) return 0;
    int n = emerg_nearest(a);
    if (i < n) {
        const airport_t *ap = &airports[em_ai[i]];
        sb_s(b, i ? "            " : "Nearest:  "); sb_s(b, ap->id); sb_s(b, "  ");
        sb_f(b, em_d[i], 0); sb_s(b, " nm at "); sb_i(b, (s64)(gc_bearing(a->lat, a->lon, ap->lat, ap->lon) + 0.5)); sb_c(b, (char)0xb0);
        sb_s(b, ", "); sb_thou(b, ap_longest(ap)); sb_s(b, " ft runway");
        return 1;
    }
    if (i == n) {
        const char *rt = swim_route(a->flight);
        if (!rt[0]) return 0;
        sb_s(b, "Filed with the FAA:  "); sb_s(b, rt);
        return 1;
    }
    return 0;
}
