/* FAA tracks of aircraft this receiver does not hear, from the tar1090x-extras
 * service, as extras/tracks.json:
 *
 *   {"t": unix seconds, "src": "...",
 *    "tais": [[callsign, hex, type, lat, lon, alt ft, speed kt, track, from, to,
 *              age s, squawk, approach control], ...],
 *    "tfms": [[callsign, hex, type, lat, lon, alt ft, speed kt, track, from, to,
 *              age s], ...]}
 *
 * tais: the approach controls' radar tracks (STDDS TAIS), every few seconds,
 * with or without ADS-B (Mode C only aircraft too). tfms: the TFMS position
 * reports of flights near the receiver, about once a minute each, with no
 * address. The map draws the ones not heard here, outlined lime green (TAIS)
 * or cyan (TFMS), filled with the altitude colour and moved on along their
 * track since the report; each is a layer in Options > Map. A flight in both
 * comes only as TAIS, and one the surface radar is drawing (surface.h) not at all. Asked for every 5 s while either layer is on and the
 * extras service has FAA data; after a 404 every 10 minutes, after another
 * failure every 30 s. Not on the board page's surface map (embed). */

typedef struct {
    u32 addr;
    char flight[10], hex[8], type[8], from[6], to[6], tracon[6], sq[6];
    float lat, lon, alt, spd, trk, age;
    u8 src, has_alt, has_spd, has_trk, shape;   /* src 0 TAIS, 1 TFMS */
    float shape_scale;
} trk_t;
#define TRK_N 3000
static trk_t *trks;
static int trk_n, trk_state;   /* 0 not asked, 1 asked, 2 have it, 3 none (404), 4 failed */
static double trk_ms, trk_loaded_ms;

static void tracks_list(js_t *j, int src) {
    static ac_t tmp;   /* for the icon of its type */
    int f3 = 1;
    while (js_elem(j, &f3)) {
        if (trk_n >= TRK_N || !js_eat(j, '[')) { js_skip(j); continue; }
        trk_t *g = &trks[trk_n]; zero_bytes(g, sizeof(*g));
        g->src = (u8)src;
        int f4 = 1, k = 0;
        while (js_elem(j, &f4)) {
            int pc = js_peek(j);
            if (pc == 'n') js_skip(j);
            else if (k == 0) js_str_or_null(j, g->flight, sizeof(g->flight));
            else if (k == 1) js_str_or_null(j, g->hex, sizeof(g->hex));
            else if (k == 2) js_str_or_null(j, g->type, sizeof(g->type));
            else if (k == 8) js_str_or_null(j, g->from, sizeof(g->from));
            else if (k == 9) js_str_or_null(j, g->to, sizeof(g->to));
            else if (k == 11) js_str_or_null(j, g->sq, sizeof(g->sq));
            else if (k == 12) js_str_or_null(j, g->tracon, sizeof(g->tracon));
            else if (pc == '"') js_skip(j);
            else {
                float v = (float)js_num(j);
                if (k == 3) g->lat = v; else if (k == 4) g->lon = v;
                else if (k == 5) { g->alt = v; g->has_alt = 1; }
                else if (k == 6) { g->spd = v; g->has_spd = 1; }
                else if (k == 7) { g->trk = v; g->has_trk = 1; }
                else if (k == 10) g->age = v;
            }
            k++;
        }
        if (k < 5 || (!g->lat && !g->lon)) continue;
        if (g->hex[0]) { int non; g->addr = parse_hex(g->hex, &non) | (non ? NONICAO : 0); }
        zero_bytes(&tmp, sizeof(tmp));
        scpy(tmp.type, g->type, sizeof(tmp.type));
        ac_pick_shape(&tmp);
        g->shape = tmp.shape; g->shape_scale = tmp.shape_scale;
        trk_n++;
    }
}

static void tracks_loaded(const char *buf, u32 len) {
    js_t j; char key[20]; int f1 = 1;
    js_init(&j, buf, len);
    if (!js_eat(&j, '{')) { trk_state = 3; return; }
    if (!trks) trks = xmalloc(TRK_N * sizeof(trk_t));
    if (!trks) return;
    trk_n = 0;
    while (js_member(&j, &f1, key, sizeof(key))) {
        int src = seq(key, "tais") ? 0 : seq(key, "tfms") ? 1 : -1;
        if (src < 0 || !js_eat(&j, '[')) { js_skip(&j); continue; }
        tracks_list(&j, src);
    }
    trk_state = 2; trk_loaded_ms = now_ms;
}

/* is it heard here: by its address, else by its callsign, else (a track with neither) an
 * aircraft squawking the same code within 5 nm; its position less than a minute old */
static int trk_heard(const trk_t *g) {
    const ac_t *a = 0;
    if (g->addr) a = ac_find(g->addr);
    if (!a && g->flight[0])
        for (int i = 0; i < nac && !a; i++) if (seq(acs[i].flight, g->flight) && now_ms - acs[i].present_ms < 30000) a = &acs[i];
    if (!a && !g->addr && !g->flight[0] && g->sq[0])
        for (int i = 0; i < nac && !a; i++) {
            const ac_t *c = &acs[i];
            if (seq(c->squawk, g->sq) && c->has_pos && now_ms - c->pos_ms < 60000
                && fabs_(c->lat - g->lat) < 0.085 && fabs_(c->lon - g->lon) * MAX(0.2, cos_(g->lat * PI / 180)) < 0.085) a = c;
        }
    return a && a->has_pos && now_ms - a->pos_ms < 60000;
}

/* where it is now: moved on along its track since the report (TAIS 15 s at most, TFMS 2 minutes) */
static void trk_pos(const trk_t *g, double *lat, double *lon) {
    *lat = g->lat; *lon = g->lon;
    double dt = CLAMP((now_ms - trk_loaded_ms) / 1000 + g->age, 0, g->src ? 120 : 15);
    if (g->has_spd && g->has_trk && g->spd >= 30 && dt > 0) {
        double nm = g->spd * dt / 3600, s, c; sincos_(g->trk * PI / 180, &s, &c);
        *lat += nm * c / 60; *lon += nm * s / (60 * MAX(0.01, cos_(*lat * PI / 180)));
    }
}

/* is the surface radar (surface.h) drawing it: the same address or callsign, zoomed in where
 * surface.json is fresh. That one is newer (about once a second), so it is drawn instead. */
static int trk_on_surface(const trk_t *g) {
    if (!srf_n || V.z < 11 || now_ms - srf_loaded_ms > 60000) return 0;
    for (int i = 0; i < srf_n; i++) {
        const srf_t *f = &srfs[i];
        if ((g->addr && f->addr == g->addr) || (g->flight[0] && seq(f->flight, g->flight))) return !srf_heard(f);
    }
    return 0;
}

static int tracks_on(void) { return !embed && (map_layers & (ML_TAIS | ML_TFMS)) != 0; }   /* not on the board page's surface map */

static void tracks_pump(double t) {
    if (swim_state != 2 || rp_on || trk_state == 1 || !tracks_on()) return;
    double every = trk_state == 3 ? 600000 : trk_state == 4 ? 30000 : 5000;
    if (trk_state != 0 && t - trk_ms < every) return;
    trk_state = 1; trk_ms = t; request(F_TRACKS, 0, "extras/tracks.json", 1);
}

static void draw_tracks(double now) {
    (void)now;
    if (!trk_n || !tracks_on() || rp_on || now_ms - trk_loaded_ms > 60000) return;
    float u = V.dpr;
    int lab = labels_on(), f = font_pick(0, 10.5f * u), fb = font_pick(1, 11 * u);
    static ac_t tmp;
    for (int pass = 1; pass >= 0; pass--) {   /* TFMS first, TAIS (newer) on top */
        if (!(map_layers & (pass ? ML_TFMS : ML_TAIS))) continue;
        for (int i = 0; i < trk_n; i++) {
            const trk_t *g = &trks[i];
            if (g->src != pass || trk_heard(g) || trk_on_surface(g)) continue;
            double lat, lon; trk_pos(g, &lat, &lon);
            float x = (float)((merc_x(lon) - V.vx0) * V.scale), y = (float)((merc_y(lat) - V.vy0) * V.scale);
            if (x < -60 || y < -60 || x > V.W + 60 || y > V.H + 60) continue;
            zero_bytes(&tmp, sizeof(tmp));
            tmp.shape = g->shape; tmp.shape_scale = g->shape_scale ? g->shape_scale : 1;
            tmp.has_track = g->has_trk; tmp.track = g->trk;
            /* lime green: an approach control's radar (TAIS); cyan: TFMS. Filled by altitude */
            u32 line = pass ? RGB(0, 225, 255) : RGB(70, 235, 40);
            draw_icon(&tmp, x, y, g->has_alt ? alt_color(g->alt) : RGB(200, 200, 200), line, 1.9f);
            if (lab) {
                char l1[32], l2[40]; sb_t b;
                sb_init(&b, l1, sizeof(l1));
                sb_s(&b, g->flight[0] ? g->flight : g->hex[0] ? g->hex : g->sq[0] ? g->sq : "?");
                if (g->type[0]) { sb_s(&b, "  "); sb_s(&b, g->type); }
                sb_init(&b, l2, sizeof(l2));
                if (pass) sb_s(&b, "TFMS");
                else { sb_s(&b, "TAIS"); if (g->tracon[0]) { sb_c(&b, ' '); sb_s(&b, g->tracon); } }
                if (g->has_alt) { sb_s(&b, "  "); fmt_altv(&b, g->alt); sb_c(&b, ' '); sb_s(&b, alt_unit()); }
                float lx = x + tmp.sr + 3 * u, ly = y - 1 * u;
                u32 col = pass ? (dark_map ? RGB(120, 230, 250) : RGB(0, 110, 140)) : (dark_map ? RGB(150, 240, 120) : RGB(40, 120, 20));
                draw_text_halo(FB, V.W, V.H, fb, lx, ly, l1, col, HALO, 1.4f * u);
                draw_text_halo(FB, V.W, V.H, f, lx, ly + fonts[fb].ascent + 1 * u, l2, col, HALO, 1.4f * u);
            }
        }
    }
}
