/* The selected aircraft's filed route and the fixes ahead, from the FAA (FAA SWIM,
 * through the tar1090x-extras service): extras/routes/<first two hex characters>.json,
 *
 *   {"aircraft": {"<hex>": [callsign, "KBNA.KRSTA4.OLSIE..IIU..KORD/2241", [["OLSIE", eta], ...],
 *                           [["KBNA", lat, lon], ["CERAH", lat, lon], ...]], ...}}
 *
 * The FAA sends the fixes by name only, with its estimated time at each; they go
 * in the info panel as text. The service places the route on the map from the
 * FAA's fixes, airways and procedures (extras/nasr.py): the last element, drawn
 * as a gray dashed line with the fixes for the selected aircraft only, the part
 * behind it dimmer. Without the service (or SWIM) the files are 404s and the
 * panel and map are as before. */

#define FR_WP 24
static char fr_cs[10], fr_rt[200];
static struct { char fix[8]; double t; } fr_wp[FR_WP];
#define FR_PT 200
static struct { char n[12]; double lat, lon; } fr_pt[FR_PT];
static int fr_npt;
/* the approach control's data (FAA STDDS TAIS), the 5th element: {"tracon", "asg", "sp", "rules"} */
static struct { char tracon[6], sp[16], rules[6]; double asg; int have; } fr_ap;
static int fr_nwp, fr_state;   /* 0 not asked, 1 asked, 2 have it, 3 none */
static u32 fr_addr;
static double fr_ms;

static void filed_pump(void) {
    if (selected_addr != fr_addr) { fr_addr = selected_addr; fr_state = 0; fr_nwp = 0; fr_npt = 0; fr_ap.have = 0; fr_rt[0] = fr_cs[0] = 0; }
    if (!fr_addr || fr_state == 1 || !swf_count) return;
    const ac_t *a = ac_find(fr_addr);
    if (!a || a->hex[0] == '~' || !a->hex[1]) return;
    /* the fixes ahead and the approach control's data change as it flies: every minute; a 404 only means none for this group of aircraft */
    if (fr_state == 0 || now_ms - fr_ms > 60000) {
        char url[48]; sb_t b; sb_init(&b, url, sizeof(url));
        sb_s(&b, "extras/routes/"); sb_c(&b, a->hex[0]); sb_c(&b, a->hex[1]); sb_s(&b, ".json");
        fr_state = 1; fr_ms = now_ms;
        request(F_FILED, fr_addr, url, 1);
    }
}

static void filed_loaded(u32 addr, const char *buf, u32 len, int ok) {
    if (addr != fr_addr) return;
    if (!ok) { fr_state = 3; return; }
    fr_state = 2; fr_nwp = 0; fr_npt = 0; fr_ap.have = 0; fr_rt[0] = fr_cs[0] = 0;
    const ac_t *a = ac_find(addr);
    if (!a) return;
    js_t j; char key[16]; int f1 = 1;
    js_init(&j, buf, len);
    if (!js_eat(&j, '{')) return;
    while (js_member(&j, &f1, key, sizeof(key))) {
        if (!seq(key, "aircraft") || !js_eat(&j, '{')) { js_skip(&j); continue; }
        int f2 = 1;
        while (js_member(&j, &f2, key, sizeof(key))) {
            if (!seq(key, a->hex) || !js_eat(&j, '[')) { js_skip(&j); continue; }
            int f3 = 1, idx = 0;
            while (js_elem(&j, &f3)) {
                int c = js_peek(&j);
                if (idx == 0 && c == '"') js_str(&j, fr_cs, sizeof(fr_cs));
                else if (idx == 1 && c == '"') js_str(&j, fr_rt, sizeof(fr_rt));
                else if (idx == 2 && js_eat(&j, '[')) {
                    int f4 = 1;
                    while (js_elem(&j, &f4)) {
                        if (!js_eat(&j, '[')) { js_skip(&j); continue; }
                        int f5 = 1, k = 0; char fix[8] = ""; double t = 0;
                        while (js_elem(&j, &f5)) {
                            int c2 = js_peek(&j);
                            if (k == 0 && c2 == '"') js_str(&j, fix, sizeof(fix));
                            else if (k == 1 && c2 != '"' && c2 != 'n') t = js_num(&j);
                            else js_skip(&j);
                            k++;
                        }
                        if (fix[0] && fr_nwp < FR_WP) { scpy(fr_wp[fr_nwp].fix, fix, sizeof(fr_wp[0].fix)); fr_wp[fr_nwp].t = t; fr_nwp++; }
                    }
                }
                else if (idx == 3 && js_eat(&j, '[')) {   /* the route on the map */
                    int f4 = 1;
                    while (js_elem(&j, &f4)) {
                        if (!js_eat(&j, '[')) { js_skip(&j); continue; }
                        int f5 = 1, k = 0; char nm[12] = ""; double la = 999, lo = 999;
                        while (js_elem(&j, &f5)) {
                            int c2 = js_peek(&j);
                            if (k == 0 && c2 == '"') js_str(&j, nm, sizeof(nm));
                            else if (k == 1 && c2 != '"' && c2 != 'n') la = js_num(&j);
                            else if (k == 2 && c2 != '"' && c2 != 'n') lo = js_num(&j);
                            else js_skip(&j);
                            k++;
                        }
                        if (la >= -90 && la <= 90 && lo >= -180 && lo <= 180 && fr_npt < FR_PT) {
                            scpy(fr_pt[fr_npt].n, nm, sizeof(fr_pt[0].n)); fr_pt[fr_npt].lat = la; fr_pt[fr_npt].lon = lo; fr_npt++;
                        }
                    }
                }
                else if (idx == 4 && js_eat(&j, '{')) {   /* the approach control's data */
                    int f4 = 1; char k2[10];
                    zero_bytes(&fr_ap, sizeof(fr_ap)); fr_ap.have = 1;
                    while (js_member(&j, &f4, k2, sizeof(k2))) {
                        int c2 = js_peek(&j);
                        if (seq(k2, "tracon") && c2 == '"') js_str(&j, fr_ap.tracon, sizeof(fr_ap.tracon));
                        else if (seq(k2, "sp") && c2 == '"') js_str(&j, fr_ap.sp, sizeof(fr_ap.sp));
                        else if (seq(k2, "rules") && c2 == '"') js_str(&j, fr_ap.rules, sizeof(fr_ap.rules));
                        else if (seq(k2, "asg") && c2 != '"' && c2 != 'n') fr_ap.asg = js_num(&j);
                        else js_skip(&j);
                    }
                }
                else js_skip(&j);
                idx++;
            }
        }
    }
}

/* "Approach I90  assigned 11,000 ft  scratchpad DXE  VFR": what the approach control has; 0 if nothing */
static int filed_approach(const ac_t *a, sb_t *b) {
    if (fr_state != 2 || selected_addr != fr_addr || !fr_ap.have || !seq(fr_cs, a->flight)) return 0;
    sb_s(b, "Approach "); sb_s(b, fr_ap.tracon[0] ? fr_ap.tracon : "control");
    if (fr_ap.asg > 0) { sb_s(b, "  assigned "); fmt_altv(b, fr_ap.asg); sb_c(b, ' '); sb_s(b, alt_unit()); }
    if (fr_ap.sp[0]) { sb_s(b, "  scratchpad "); sb_s(b, fr_ap.sp); }
    if (fr_ap.rules[0]) { sb_s(b, "  "); sb_s(b, fr_ap.rules); }
    return 1;
}

/* the route's point nearest the aircraft's position: the segment it is on, so the
 * points up to that segment's start are behind it; -1 without a route to draw */
static int filed_on_segment(const ac_t *a) {
    if (fr_state != 2 || selected_addr != fr_addr || fr_npt < 2 || !seq(fr_cs, a->flight)) return -1;
    if (!a->has_pos) return 0;
    double px = merc_x(a->lon), py = merc_y(a->lat), best = 1e30; int seg = 0;
    for (int i = 0; i + 1 < fr_npt; i++) {
        double ax = merc_x(fr_pt[i].lon), ay = merc_y(fr_pt[i].lat), bx = merc_x(fr_pt[i + 1].lon), by = merc_y(fr_pt[i + 1].lat);
        double dx = bx - ax, dy = by - ay, l2 = dx * dx + dy * dy, t = l2 > 0 ? ((px - ax) * dx + (py - ay) * dy) / l2 : 0;
        t = CLAMP(t, 0, 1);
        double ex = ax + t * dx - px, ey = ay + t * dy - py, d = ex * ex + ey * ey;
        if (d < best) { best = d; seg = i; }
    }
    return seg;
}

/* a line cut to the screen (with a margin), so a long leg at a close zoom stays a few dashes; 0 if off screen */
static int fr_clip(float *x0, float *y0, float *x1, float *y1) {
    float m = 40, xmin = -m, ymin = -m, xmax = V.W + m, ymax = V.H + m, t0 = 0, t1 = 1, dx = *x1 - *x0, dy = *y1 - *y0;
    float p[4] = { -dx, dx, -dy, dy }, q[4] = { *x0 - xmin, xmax - *x0, *y0 - ymin, ymax - *y0 };
    for (int i = 0; i < 4; i++) {
        if (p[i] == 0) { if (q[i] < 0) return 0; continue; }
        float r = q[i] / p[i];
        if (p[i] < 0) { if (r > t1) return 0; if (r > t0) t0 = r; }
        else { if (r < t0) return 0; if (r < t1) t1 = r; }
    }
    float ax = *x0 + t0 * dx, ay = *y0 + t0 * dy;
    *x1 = *x0 + t1 * dx; *y1 = *y0 + t1 * dy; *x0 = ax; *y0 = ay;
    return 1;
}

/* the map: the selected aircraft's filed route, gray and dashed, its fixes as small
 * marks with their names from zoom 6.5 (and the FAA's time at the ones ahead); the
 * part behind the aircraft dimmer */
static void filed_draw(void) {
    const ac_t *a = selected_addr ? ac_find(selected_addr) : 0;
    int seg = a ? filed_on_segment(a) : -1;
    if (seg < 0) return;
    float u = V.dpr;
    u32 col = dark_map ? RGB(165, 170, 182) : RGB(105, 110, 122);
    float sx[FR_PT], sy[FR_PT];
    for (int i = 0; i < fr_npt; i++) {
        sx[i] = (float)((merc_x(fr_pt[i].lon) - V.vx0) * V.scale);
        sy[i] = (float)((merc_y(fr_pt[i].lat) - V.vy0) * V.scale);
    }
    float ax = a->has_pos ? (float)((merc_x(a->lon) - V.vx0) * V.scale) : sx[seg + 1];
    float ay = a->has_pos ? (float)((merc_y(a->lat) - V.vy0) * V.scale) : sy[seg + 1];
    for (int i = 0; i + 1 < fr_npt; i++) {
        /* the leg it is on is dim up to the aircraft and bright after it */
        float x0 = sx[i], y0 = sy[i], x1 = sx[i + 1], y1 = sy[i + 1];
        for (int part = 0; part < 2; part++) {
            float p0x = x0, p0y = y0, p1x = x1, p1y = y1; int behind = i < seg;
            if (i == seg) { if (part == 0) { p1x = ax; p1y = ay; behind = 1; } else { p0x = ax; p0y = ay; } }
            else if (part) break;
            if (!fr_clip(&p0x, &p0y, &p1x, &p1y)) continue;
            float pts[4] = { p0x, p0y, p1x, p1y };
            acc_dashed(&ACC, pts, 2, 1.6f * u, 6 * u, 4 * u);
            acc_fill(&ACC, FB, col, behind ? 0.35f : 0.85f);
        }
    }
    int f = font_pick(0, 10 * u), labels = V.z >= 6.5;
    double tn = json_now > 0 ? json_now : now_ms / 1000;
    for (int i = 0; i < fr_npt; i++) {
        float x = sx[i], y = sy[i];
        if (x < -20 || y < -20 || x > V.W + 20 || y > V.H + 20) continue;
        int behind = i <= seg && !(i == seg && !a->has_pos);
        float r = 2.6f * u;
        float tri[6] = { x, y - r * 1.2f, x + r, y + r * 0.7f, x - r, y + r * 0.7f };   /* a fix's triangle */
        acc_poly(&ACC, tri, 3); acc_fill(&ACC, FB, col, behind ? 0.4f : 0.95f);
        if (!labels) continue;
        char t[24]; sb_t b; sb_init(&b, t, sizeof(t));
        sb_s(&b, fr_pt[i].n);
        if (!behind)   /* the FAA's time at it */
            for (int k = 0; k < fr_nwp; k++)
                if (seq(fr_wp[k].fix, fr_pt[i].n) && fr_wp[k].t > tn - 60) { sb_c(&b, ' '); fmt_utc(&b, fr_wp[k].t * 1000, 0); break; }
        u32 tc = behind ? (dark_map ? RGB(105, 108, 118) : RGB(160, 163, 172)) : col;
        draw_text_halo(FB, V.W, V.H, f, x + 5 * u, y - 4 * u, t, tc, HALO, 1.2f * u);
    }
}

/* the filed route for the panel, cut into lines of about width characters at the
 * dots between its parts; line i, or 0 when there are no more */
static int filed_route_line(const ac_t *a, int i, int width, sb_t *b) {
    if (fr_state != 2 || selected_addr != fr_addr || !fr_rt[0] || !seq(fr_cs, a->flight)) return 0;
    int n = slen(fr_rt), start = 0, line = 0;
    while (start < n) {
        int end = start + width - (line ? 2 : 7);
        if (end >= n) end = n;
        else { int k = end; while (k > start + 8 && fr_rt[k] != '.') k--; if (k > start + 8) end = k + 1; }
        if (line == i) {
            sb_s(b, line ? "  " : "Filed  ");
            for (int k = start; k < end; k++) sb_c(b, fr_rt[k]);
            return 1;
        }
        start = end; line++;
    }
    return 0;
}

/* the next fixes ahead with the FAA's estimated times, on one line; 0 if none are known */
static int filed_next_fixes(const ac_t *a, int max, sb_t *b) {
    if (fr_state != 2 || selected_addr != fr_addr || !fr_nwp || !seq(fr_cs, a->flight)) return 0;
    double tn = json_now > 0 ? json_now : now_ms / 1000;
    int shown = 0;
    for (int i = 0; i < fr_nwp && shown < max; i++) {
        if (fr_wp[i].t > 0 && fr_wp[i].t < tn - 60) continue;   /* passed */
        sb_s(b, shown ? "  " : "Next  ");
        sb_s(b, fr_wp[i].fix);
        if (fr_wp[i].t > 0) { sb_c(b, ' '); fmt_utc(b, fr_wp[i].t * 1000, 0); }
        shown++;
    }
    return shown > 0;
}
