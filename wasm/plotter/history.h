/* Trail history at page load, from the snapshots tar1090 already keeps.
 *
 * tar1090.sh writes data/aircraft.json snapshots every INTERVAL seconds into
 * gzip chunks under chunks/ (chunks.json lists them, oldest first, followed by
 * current_large.gz and current_small.gz). Each chunk is
 *   {"files":[{"now":<unix s>,"aircraft":[[hex, alt|"ground", gs, track, lat, lon, seen_pos, type, flight, messages], ...]}, ...]}
 * After the first aircraft.json, the chunks covering the last hist_minutes are
 * fetched one at a time, oldest first. Positions of aircraft that are being
 * received now, older than their first live trail point, are thinned like live
 * trails and staged; when the last chunk is in they are put in front of each
 * trail.
 */

static char chunks_url[96];        /* config chunks=; empty: no history */
static int hist_minutes = 60;      /* setting: 0 off */
static int hist_state;             /* 0 not started, 1 list requested, 2 loading, 3 done */
#define HIST_MAX 256
static char hist_names[HIST_MAX][28];
static int hist_n, hist_next, hist_inflight;
static u32 hist_points;
static int hist_snap_rows;   /* aircraft with positions in the snapshot being read (statistics) */

static void hist_stage(ac_t *a, double mx, double my, float alt, float track, double t_ms) {
    if (a->hn && !trail_keep(t_ms - a->hl_ms, track, a->hl_track, alt, a->hl_alt)) return;
    if (a->hn == a->hcap) {
        if (a->hcap < TRAIL) {
            u16 nc = (u16)MIN(TRAIL, a->hcap ? a->hcap * 2 : 64);
            float *nb = xmalloc((u32)nc * 3 * sizeof(float));
            if (!nb) return;
            if (a->hb) { copy_bytes(nb, a->hb, (u32)a->hn * 3 * sizeof(float)); xfree(a->hb); }
            a->hb = nb; a->hcap = nc;
        } else {   /* full: keep the newer half */
            u16 keep = TRAIL / 2;
            __builtin_memmove(a->hb, a->hb + (a->hn - keep) * 3, (u32)keep * 3 * sizeof(float));
            a->hn = keep;
        }
    }
    if (!a->hn && !a->hf_unix) a->hf_unix = t_ms / 1000;
    float *p = a->hb + a->hn * 3;
    p[0] = (float)mx; p[1] = (float)my; p[2] = alt;
    a->hn++;
    a->hl_ms = t_ms; a->hl_track = track; a->hl_alt = alt;
    hist_points++;
}

/* staged history + live trail, newest TRAIL points, back into the ring */
static void hist_merge(ac_t *a) {
    if (!a->hn) return;
    static float tmp[TRAIL * 3];
    int n = 0;
    int live = a->tn, hist = a->hn;
    if (hist + live > TRAIL) hist = MAX(0, TRAIL - live);
    for (int i = a->hn - hist; i < a->hn; i++, n++) {
        tmp[3 * n] = a->hb[3 * i]; tmp[3 * n + 1] = a->hb[3 * i + 1]; tmp[3 * n + 2] = a->hb[3 * i + 2];
    }
    for (int i = MAX(0, live - (TRAIL - n)); i < live; i++, n++) {
        int idx = (a->thead + TRAIL - a->tn + i) % TRAIL;
        tmp[3 * n] = a->tx[idx]; tmp[3 * n + 1] = a->ty[idx]; tmp[3 * n + 2] = a->talt[idx];
    }
    for (int i = 0; i < n; i++) { a->tx[i] = tmp[3 * i]; a->ty[i] = tmp[3 * i + 1]; a->talt[i] = tmp[3 * i + 2]; }
    a->tn = (u16)n;
    a->thead = (u16)(n % TRAIL);
    if (!live) { a->tl_ms = a->hl_ms; a->tl_track = a->hl_track; a->tl_alt = a->hl_alt; }
    if (a->hf_unix > 0) a->trail_first_unix = a->hf_unix;   /* a later, longer load only adds older points */
    a->hf_unix = 0;
    xfree(a->hb); a->hb = 0; a->hn = a->hcap = 0;
}

static void hist_row(js_t *j, double snap_now) {
    char hex[12] = "", g[12], flight[10] = "";   /* [7] is the message source, not the aircraft type */
    double alt = 0, track = -1, lat = 0, lon = 0, seen_pos = 0;
    int ground = 0, has_alt = 0, has_lat = 0, has_lon = 0, idx = 0, f = 1;
    j->p++;   /* '[' */
    while (js_elem(j, &f)) {
        int c = js_peek(j);
        if (c == 'n') { js_skip(j); idx++; continue; }
        switch (idx) {
        case 0: js_str(j, hex, sizeof(hex)); break;
        case 1:
            if (c == '"') { js_str(j, g, sizeof(g)); ground = seq(g, "ground"); has_alt = ground; }
            else { alt = js_num(j); has_alt = 1; }
            break;
        case 3: track = js_num(j); break;
        case 4: lat = js_num(j); has_lat = 1; break;
        case 5: lon = js_num(j); has_lon = 1; break;
        case 6: seen_pos = js_num(j); break;
        case 8: if (c == '"') js_str(j, flight, sizeof(flight)); else js_skip(j); break;
        default: js_skip(j);
        }
        idx++;
    }
    if (!hex[0] || !has_lat || !has_lon || seen_pos > 30) return;
    int non;
    u32 addr = parse_hex(hex, &non) | (non ? NONICAO : 0);
    double t = snap_now - seen_pos;
    float altk = ground ? -1 : has_alt ? (float)alt : -2;
    trim_right(flight);
    rp_add(addr, hex, flight, 0, t, lat, lon, altk);   /* replay.h: every aircraft, not only the ones here now */
    hist_snap_rows++;
    if (rp_page) return;   /* the board page's replay: not for the trails of now */
    ac_t *a = ac_find(addr);
    if (!a) return;
    if (a->trail_first_unix > 0 && t >= a->trail_first_unix - 0.5) return;
    hist_stage(a, merc_x(lon), merc_y(lat), altk, track == track ? (float)track : -1, t * 1000);
}

static void hist_chunk(const char *buf, u32 len) {
    js_t j; char key[16]; int first = 1;
    js_init(&j, buf, len);
    if (!js_eat(&j, '{')) return;
    while (js_member(&j, &first, key, sizeof(key))) {
        if (!seq(key, "files") || js_peek(&j) != '[') { js_skip(&j); continue; }
        int f = 1;
        j.p++;
        while (js_elem(&j, &f)) {
            int f2 = 1; char k2[16];
            double snap_now = 0;
            if (!js_eat(&j, '{')) { j.err = 1; break; }
            while (js_member(&j, &f2, k2, sizeof(k2))) {
                if (seq(k2, "now")) snap_now = js_num(&j);
                else if (seq(k2, "aircraft") && js_peek(&j) == '[' && snap_now > 0) {
                    int f3 = 1;
                    j.p++;
                    hist_snap_rows = 0;
                    while (js_elem(&j, &f3)) {
                        if (js_peek(&j) == '[') hist_row(&j, snap_now);
                        else js_skip(&j);
                    }
                    st_put(snap_now, (float)hist_snap_rows, -1);
                } else js_skip(&j);
            }
        }
    }
}

/* chunks.json: pick the chunks that reach back hist_minutes */
static void hist_list(const char *buf, u32 len, double server_now) {
    js_t j; char key[16], name[28]; int first = 1;
    hist_n = 0;
    js_init(&j, buf, len);
    if (!js_eat(&j, '{')) return;
    while (js_member(&j, &first, key, sizeof(key))) {
        if (!seq(key, "chunks") || js_peek(&j) != '[') { js_skip(&j); continue; }
        int f = 1;
        j.p++;
        while (js_elem(&j, &f)) {
            if (js_str(&j, name, sizeof(name)) < 0) break;
            /* chunk_<ms>.gz: written when the chunk was closed, so it covers the time before */
            if (name[0] == 'c' && name[1] == 'h') {
                double ms = 0;
                for (const char *p = name + 6; *p >= '0' && *p <= '9'; p++) ms = ms * 10 + (*p - '0');
                if (server_now > 0 && ms / 1000 < server_now - hist_minutes * 60.0 - 120) continue;
            }
            if (hist_n < HIST_MAX) scpy(hist_names[hist_n++], name, sizeof(hist_names[0]));
            else {   /* keep the newest */
                for (int i = 1; i < HIST_MAX; i++) scpy(hist_names[i - 1], hist_names[i], sizeof(hist_names[0]));
                scpy(hist_names[HIST_MAX - 1], name, sizeof(hist_names[0]));
            }
        }
    }
}

static void hist_request_next(void) {
    if (hist_next >= hist_n) {
        for (int i = 0; i < nac; i++) hist_merge(&acs[i]);
        hist_state = 3;
        char m[64]; sb_t b; sb_init(&b, m, sizeof(m));
        sb_s(&b, "plotter: trail history "); sb_i(&b, hist_points); sb_s(&b, " points");
        logs(m);
        return;
    }
    char url[160]; sb_t b; sb_init(&b, url, sizeof(url));
    sb_s(&b, chunks_url); sb_c(&b, '/'); sb_s(&b, hist_names[hist_next]);
    int current = hist_names[hist_next][0] == 'c' && hist_names[hist_next][1] == 'u';
    hist_inflight = 1;
    request(F_HIST, (u32)hist_next, url, current);
}

/* every frame */
static void hist_pump(void) {
    if (hist_state || !chunks_url[0] || hist_minutes <= 0 || !last_update_ms || json_now <= 0) return;
    char url[128]; sb_t b; sb_init(&b, url, sizeof(url));
    sb_s(&b, chunks_url); sb_s(&b, "/chunks.json");
    hist_state = 1;
    request(F_HIST_LIST, 0, url, 1);
}

static void hist_fetched(u32 kind, u32 idx, char *buf, u32 len, int ok) {
    if (kind == F_HIST_LIST) {
        if (ok) hist_list(buf, len, json_now);
        hist_state = 2; hist_next = 0;
        if (!ok) hist_n = 0;
        hist_request_next();
    } else if (hist_state == 2 && (int)idx == hist_next) {
        if (ok) hist_chunk(buf, len);
        hist_inflight = 0;
        hist_next++;
        hist_request_next();
    }
    xfree(buf);
}
