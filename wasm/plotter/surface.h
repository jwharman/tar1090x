/* FAA surface surveillance (ASDE-X and ASSC) from the wasm1090-extras service,
 * as extras/surface.json:
 *
 *   {"t": unix seconds, "src": "...", "airports": {"KDFW": [[callsign, hex, type,
 *    lat, lon, alt ft, speed kt, heading, from, to, airborne 0/1, age s], ...]}}
 * (altitude above sea level; on the ground it reads a little under the field's)
 *
 * the aircraft on and just around the big airports that have surface radar,
 * about once a second. A receiver rarely hears aircraft on the ground more
 * than a few miles away, so these fill in what it cannot: drawn on the map,
 * zoomed in, for the aircraft not heard here, in their own colour, and listed
 * by the board page (boardpage.h) as source "FAA". Asked for every 3 s while
 * the map is zoomed in near an airport the file has, every 30 s elsewhere,
 * and never when the extras service has no FAA data; after a 404 every 10
 * minutes, after another failure every 30 s. */

typedef struct {
    u32 addr;
    char flight[10], hex[8], type[8], from[6], to[6], ap[6];
    float lat, lon, alt, spd, hdg, age;
    u8 air, has_alt, has_spd, has_hdg, shape;
    float shape_scale;
} srf_t;
#define SF_N 600
static srf_t *srfs;
static int srf_n, srf_state;   /* srf_state 0 not asked, 1 asked, 2 have it, 3 none (404), 4 failed */
static double srf_ms, srf_loaded_ms, srf_near_ms;

static void surface_loaded(const char *buf, u32 len) {
    js_t j; char key[20]; int f1 = 1;
    js_init(&j, buf, len);
    if (!js_eat(&j, '{')) { srf_state = 3; return; }
    if (!srfs) srfs = xmalloc(SF_N * sizeof(srf_t));
    if (!srfs) return;
    static ac_t tmp;   /* for the icon of its type */
    srf_n = 0;
    while (js_member(&j, &f1, key, sizeof(key))) {
        if (!seq(key, "airports") || !js_eat(&j, '{')) { js_skip(&j); continue; }
        int f2 = 1; char ap[8];
        while (js_member(&j, &f2, ap, sizeof(ap))) {
            if (!js_eat(&j, '[')) { js_skip(&j); continue; }
            int f3 = 1;
            while (js_elem(&j, &f3)) {
                if (srf_n >= SF_N || !js_eat(&j, '[')) { js_skip(&j); continue; }
                srf_t *g = &srfs[srf_n]; zero_bytes(g, sizeof(*g));
                scpy(g->ap, ap, sizeof(g->ap));
                int f4 = 1, k = 0;
                while (js_elem(&j, &f4)) {
                    int pc = js_peek(&j);
                    if (pc == 'n') js_skip(&j);
                    else if (k == 0) js_str_or_null(&j, g->flight, sizeof(g->flight));
                    else if (k == 1) js_str_or_null(&j, g->hex, sizeof(g->hex));
                    else if (k == 2) js_str_or_null(&j, g->type, sizeof(g->type));
                    else if (k == 8) js_str_or_null(&j, g->from, sizeof(g->from));
                    else if (k == 9) js_str_or_null(&j, g->to, sizeof(g->to));
                    else if (pc == '"') js_skip(&j);
                    else {
                        float v = (float)js_num(&j);
                        if (k == 3) g->lat = v; else if (k == 4) g->lon = v;
                        else if (k == 5) { g->alt = v; g->has_alt = 1; }
                        else if (k == 6) { g->spd = v; g->has_spd = 1; }
                        else if (k == 7) { g->hdg = v; g->has_hdg = 1; }
                        else if (k == 10) g->air = v != 0;
                        else if (k == 11) g->age = v;
                    }
                    k++;
                }
                if (k < 5 || (!g->lat && !g->lon)) continue;
                {   /* in the air: by its height above the field (the file's flag, a flight level reported, is not kept up) */
                    int ai = ap_ready ? airport_by_id(g->ap) : -1;
                    if (ai >= 0 && g->has_alt) g->air = g->alt - airports[ai].elev > 250;
                    if (g->has_spd && g->spd > 200) g->air = 1;
                }
                if (g->hex[0]) { int non; g->addr = parse_hex(g->hex, &non) | (non ? NONICAO : 0); }
                zero_bytes(&tmp, sizeof(tmp));
                scpy(tmp.type, g->type, sizeof(tmp.type));
                ac_pick_shape(&tmp);
                g->shape = tmp.shape; g->shape_scale = tmp.shape_scale;
                srf_n++;
            }
        }
    }
    srf_state = 2; srf_loaded_ms = now_ms;
}

/* is this aircraft heard here: on the map (drawn), its position less than a minute old,
 * as draw_aircraft draws it; in the board's list, heard at all in the last 30 s */
static const ac_t *srf_local(const srf_t *g, int drawn) {
    const ac_t *a = 0;
    if (g->addr) a = ac_find(g->addr);
    else if (g->flight[0])
        for (int i = 0; i < nac && !a; i++) if (seq(acs[i].flight, g->flight) && now_ms - acs[i].present_ms < 30000) a = &acs[i];
    if (!a || !a->has_pos || now_ms - a->present_ms > 30000) return 0;
    return !drawn || now_ms - a->pos_ms < 60000 ? a : 0;
}
#define srf_heard(g) srf_local(g, 1)

/* where it is now: moved on along its heading since the report, for a few seconds at most */
static void srf_pos(const srf_t *g, double *lat, double *lon) {
    *lat = g->lat; *lon = g->lon;
    double dt = CLAMP((now_ms - srf_loaded_ms) / 1000 + g->age, 0, 8);
    if (g->has_spd && g->has_hdg && g->spd >= 3 && dt > 0) {
        double nm = g->spd * dt / 3600, s, c; sincos_(g->hdg * PI / 180, &s, &c);
        *lat += nm * c / 60; *lon += nm * s / (60 * MAX(0.01, cos_(*lat * PI / 180)));
    }
}

static void surface_pump(double t) {
    if (swim_state != 2 || rp_on || srf_state == 1 || V.z < 11) return;
    double every = srf_state == 3 ? 600000 : srf_state == 4 ? 30000 : t - srf_near_ms < 60000 ? 3000 : 30000;
    if (srf_state != 0 && t - srf_ms < every) return;
    srf_state = 1; srf_ms = t; request(F_SURFACE, 0, "extras/surface.json", 1);
}

static void draw_surface(double now) {
    (void)now;
    if (!srf_n) return;
    if (rp_on || V.z < 11 || now_ms - srf_loaded_ms > 60000) return;
    float u = V.dpr;
    int lab = labels_on(), f = font_pick(0, 10.5f * u), fb = font_pick(1, 11 * u);
    static ac_t tmp;
    for (int i = 0; i < srf_n; i++) {
        const srf_t *g = &srfs[i];
        if (srf_heard(g)) continue;
        double lat, lon; srf_pos(g, &lat, &lon);
        float x = (float)((merc_x(lon) - V.vx0) * V.scale), y = (float)((merc_y(lat) - V.vy0) * V.scale);
        if (x < -60 || y < -60 || x > V.W + 60 || y > V.H + 60) continue;
        srf_near_ms = now_ms;   /* one in view: ask again soon */
        int sel = g->addr && g->addr == selected_addr;
        zero_bytes(&tmp, sizeof(tmp));
        tmp.shape = g->shape; tmp.shape_scale = g->shape_scale ? g->shape_scale : 1;
        tmp.has_track = g->has_hdg; tmp.track = g->hdg;
        if (sel) {
            float r = MAX(icon_shapes[tmp.shape].w, icon_shapes[tmp.shape].h) * 0.5f * icon_scale(&tmp) + 5 * u;
            float pts[2 * 48];
            for (int k = 0; k < 48; k++) { double s, c; sincos_(2 * PI * k / 48, &s, &c); pts[2 * k] = x + r * (float)c; pts[2 * k + 1] = y + r * (float)s; }
            acc_stroke(&ACC, pts, 48, 1, 1.6f * u, 0);
            acc_fill(&ACC, FB, RGB(255, 255, 255), 1);
        }
        /* teal: seen by the FAA's surface radar, not by this receiver */
        draw_icon(&tmp, x, y, g->air ? RGB(120, 215, 230) : RGB(70, 200, 185), RGB(0, 40, 45), 1);
        if (lab || sel) {
            char l1[32], l2[32]; sb_t b;
            sb_init(&b, l1, sizeof(l1)); sb_s(&b, g->flight[0] ? g->flight : g->hex);
            if (g->type[0]) { sb_s(&b, "  "); sb_s(&b, g->type); }
            sb_init(&b, l2, sizeof(l2)); sb_s(&b, "FAA");
            if (g->has_spd && g->spd >= 3) { sb_s(&b, "  "); fmt_spd(&b, g->spd); sb_c(&b, ' '); sb_s(&b, spd_unit()); }
            float lx = x + tmp.sr + 3 * u, ly = y - 1 * u;
            u32 col = dark_map ? RGB(150, 230, 220) : RGB(0, 105, 100);
            draw_text_halo(FB, V.W, V.H, fb, lx, ly, l1, col, HALO, 1.4f * u);
            draw_text_halo(FB, V.W, V.H, f, lx, ly + fonts[fb].ascent + 1 * u, l2, col, HALO, 1.4f * u);
        }
    }
}
