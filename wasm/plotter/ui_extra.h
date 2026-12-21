/* Panels added on top of the map: alerts, the Find box, statistics and the
 * traffic replay bar; also browser notifications and the shareable page URL. */

/* ---- alerts: emergency squawks and the watch list ------------------------------- */
static u16 al_rows[32];
static int al_n;
static float al_x0, al_y0, al_x1, al_y1, al_row_h, al_top;

/* live table only: notify once when an aircraft starts alerting */
static void alerts_update(double now) {
    for (int i = 0; i < nac; i++) {
        ac_t *a = &acs[i];
        int al = now - a->present_ms < 5000 ? ac_alert(a) : 0;
        if (al && !a->alerted && (alert_flags & AL_NOTIFY)) {
            char t[120]; sb_t b; sb_init(&b, t, sizeof(t));
            sb_s(&b, a->flight[0] ? a->flight : a->reg[0] ? a->reg : a->hex);
            if (al == 1) {
                sb_s(&b, " squawking "); sb_s(&b, a->squawk[0] ? a->squawk : "?");
                sb_s(&b, seq(a->squawk, "7500") ? " (hijack)" : seq(a->squawk, "7600") ? " (radio failure)" : " (emergency)");
            } else sb_s(&b, " from your watch list is in range");
            if (a->type[0]) { sb_s(&b, ", "); sb_s(&b, a->type); }
            js_page(1, t, b.n);
        }
        a->alerted = (u8)(al != 0);
    }
}

static float draw_alerts(float y0) {
    al_x1 = 0; al_n = 0;
    for (int i = 0; i < nac && al_n < 32; i++) {
        ac_t *a = &acs[i];
        if (now_ms - a->present_ms < 30000 && ac_alert(a)) al_rows[al_n++] = (u16)i;
    }
    if (!al_n) return y0;
    float u = V.dpr, pad = 10 * u;
    int fb = font_pick(1, 12.5f * u), fn = font_pick(0, 12 * u);
    al_row_h = 18 * u;
    int rows = MIN(al_n, 8);
    al_x0 = pad; al_y0 = y0 + 8 * u; al_x1 = al_x0 + MIN(380 * u, V.W - 2 * pad);
    al_top = al_y0 + 24 * u;
    al_y1 = al_top + rows * al_row_h + 6 * u;
    panel(al_x0, al_y0, al_x1, al_y1);
    fill_rect(FB, V.W, V.H, (int)(al_x0 + u), (int)(al_y0 + u), (int)(al_x1 - u), (int)(al_y0 + 22 * u), RGB(200, 30, 30), 1);
    char t[96]; sb_t b; sb_init(&b, t, sizeof(t));
    sb_s(&b, "Alerts ("); sb_i(&b, al_n); sb_c(&b, ')');
    draw_text(FB, V.W, V.H, fb, al_x0 + pad, al_y0 + 16 * u, t, RGB(255, 255, 255), 1);
    float y = al_top;
    for (int r = 0; r < rows; r++, y += al_row_h) {
        ac_t *a = &acs[al_rows[r]];
        int al = ac_alert(a);
        sb_init(&b, t, sizeof(t));
        sb_s(&b, al == 1 ? (a->squawk[0] ? a->squawk : "EMERG") : "WATCH"); sb_s(&b, "  ");
        sb_s(&b, a->flight[0] ? a->flight : a->hex);
        if (a->type[0]) { sb_s(&b, "  "); sb_s(&b, a->type); }
        sb_s(&b, "  "); fmt_alt(&b, a); if (a->has_alt && !a->ground) { sb_c(&b, ' '); sb_s(&b, alt_unit()); }
        if (a->has_pos && have_rx) { sb_s(&b, "  "); fmt_dist(&b, gc_dist_nm(rx_lat, rx_lon, a->lat, a->lon), 0); sb_c(&b, ' '); sb_s(&b, dist_unit()); }
        if (a->addr == selected_addr) fill_rect(FB, V.W, V.H, (int)(al_x0 + u), (int)y, (int)(al_x1 - u), (int)(y + al_row_h), RGB(232, 238, 250), 1);
        draw_text(FB, V.W, V.H, fn, al_x0 + pad, y + 13 * u, t, al == 1 ? RGB(200, 0, 0) : RGB(190, 100, 0), 1);
    }
    return al_y1;
}
static int alerts_inside(float x, float y) { return al_x1 > 0 && x >= al_x0 && x < al_x1 && y >= al_y0 && y < al_y1; }
static void center_on(const ac_t *a);
static void alerts_click(float y) {
    int r = (int)((y - al_top) / al_row_h);
    if (y < al_top || r < 0 || r >= MIN(al_n, 8)) return;
    ac_t *a = &acs[al_rows[r]];
    selected_addr = a->addr;
    center_on(a);
}

/* ---- the Find box ------------------------------------------------------------ */
static float fd_x0, fd_y0, fd_x1, fd_y1, fd_wx0, fd_cx0;   /* box, Watch button, close */
static int fd_matches;
static void draw_search(void) {
    fd_x1 = 0;
    if (!search_open) return;
    float u = V.dpr, w = MIN(340 * u, V.W - 20 * u), h = 30 * u;
    float right = show_list > 0 && !compact && sb_x0 > w + 20 * u ? sb_x0 - 8 * u : V.W - 10 * u;
    fd_x1 = right; fd_x0 = right - w; fd_y0 = toolbar_y1 + 6 * u; fd_y1 = fd_y0 + h;
    if (show_options && !compact) { fd_x1 = op_x0 - 8 * u; fd_x0 = MAX(10 * u, fd_x1 - w); }
    panel(fd_x0, fd_y0, fd_x1, fd_y1);
    fd_matches = 0;
    for (int i = 0; i < nac; i++) if (search_q[0] && now_ms - acs[i].present_ms < 30000 && ac_matches(&acs[i])) fd_matches++;
    int fn = font_pick(0, 13 * u), fb = font_pick(1, 12 * u);
    char t[64]; sb_t b; sb_init(&b, t, sizeof(t));
    sb_s(&b, "Find: "); sb_s(&b, search_q);
    if ((((int)(now_ms / 500)) & 1) == 0) sb_c(&b, '_');
    float ty = (fd_y0 + fd_y1) / 2 + fonts[fn].ascent / 2.0f - u;
    draw_text(FB, V.W, V.H, fn, fd_x0 + 10 * u, ty, t, RGB(25, 30, 50), 1);
    fd_cx0 = fd_x1 - 24 * u;
    draw_text(FB, V.W, V.H, fb, fd_cx0 + 7 * u, ty, "x", RGB(110, 115, 135), 1);
    fd_wx0 = fd_cx0;
    if (search_q[0]) {
        sb_init(&b, t, sizeof(t)); sb_i(&b, fd_matches); sb_s(&b, fd_matches == 1 ? " match" : " matches");
        float bw = text_width(fb, "+ Watch") + 14 * u;
        fd_wx0 = fd_cx0 - bw - 4 * u;
        fill_rect(FB, V.W, V.H, (int)fd_wx0, (int)(fd_y0 + 5 * u), (int)(fd_cx0 - 4 * u), (int)(fd_y1 - 5 * u), RGB(40, 80, 170), 1);
        draw_text(FB, V.W, V.H, fb, fd_wx0 + 7 * u, ty, "+ Watch", RGB(255, 255, 255), 1);
        float mw = text_width(fb, t);
        draw_text(FB, V.W, V.H, fb, fd_wx0 - mw - 8 * u, ty, t, fd_matches ? RGB(40, 110, 50) : RGB(170, 60, 60), 1);
    }
}
static int search_inside(float x, float y) { return fd_x1 > 0 && x >= fd_x0 && x < fd_x1 && y >= fd_y0 && y < fd_y1; }
static void search_close(void) { search_open = 0; search_q[0] = 0; }
static void search_click(float x) {
    if (x >= fd_cx0) search_close();
    else if (search_q[0] && x >= fd_wx0) { watch_add(search_q); settings_save(); }
}
/* the first match in list order: select and centre it */
static void search_go(void) {
    ac_t *best = 0; double bd = 1e30;
    for (int i = 0; i < nac; i++) {
        ac_t *a = &acs[i];
        if (!a->has_pos || now_ms - a->present_ms > 30000 || !ac_matches(a)) continue;
        double d = have_rx ? gc_dist_nm(rx_lat, rx_lon, a->lat, a->lon) : 0;
        if (d < bd) { bd = d; best = a; }
    }
    if (best) { selected_addr = best->addr; center_on(best); }
}
/* keys while the box is open; returns 1 when the key was used */
static int search_key(int code, int ch) {
    u32 n = slen(search_q);
    if (code == 27) { search_close(); return 1; }
    if (code == 13) { search_go(); return 1; }
    if (code == 8) { if (n) search_q[n - 1] = 0; return 1; }
    if (ch >= 32 && ch < 127) { if (n + 1 < sizeof(search_q)) { search_q[n] = (char)ch; search_q[n + 1] = 0; } return 1; }
    return 0;
}

/* ---- statistics ------------------------------------------------------------- */
static int stats_state;
static double stats_ms;
static double sv_range[3], sv_pos[5], sv_msgs, sv_start;   /* from data/stats.json */
static double far_nm, fisb_rate, fisb_prev_ms;
static u32 fisb_prev;
static char far_name[12];

static void stats_loaded(const char *buf, u32 len) {
    js_t j; char key[32]; int f1 = 1;
    js_init(&j, buf, len);
    if (!js_eat(&j, '{')) return;
    while (js_member(&j, &f1, key, sizeof(key))) {
        int sec = seq(key, "last1min") ? 0 : seq(key, "last15min") ? 1 : seq(key, "total") ? 2 : -1;
        if (sec < 0 || !js_eat(&j, '{')) { js_skip(&j); continue; }
        int f2 = 1;
        while (js_member(&j, &f2, key, sizeof(key))) {
            int c = js_peek(&j);
            if (seq(key, "max_distance") && c != 'n') sv_range[sec] = js_num(&j) / 1852;
            else if (sec == 0 && seq(key, "messages_valid") && c != 'n') sv_msgs = js_num(&j);
            else if (sec == 2 && seq(key, "start") && c != 'n') sv_start = js_num(&j);
            else if (sec == 0 && seq(key, "position_count_by_type") && js_eat(&j, '{')) {
                int f3 = 1;
                for (int k = 0; k < 5; k++) sv_pos[k] = 0;
                while (js_member(&j, &f3, key, sizeof(key))) {
                    double v = js_peek(&j) == 'n' ? (js_skip(&j), 0) : js_num(&j);
                    if (seq(key, "adsb_icao") || seq(key, "adsb_icao_nt") || seq(key, "adsb_other")) sv_pos[0] += v;
                    else if (seq(key, "adsr_icao") || seq(key, "adsr_other")) sv_pos[1] += v;
                    else if (seq(key, "tisb_icao") || seq(key, "tisb_trackfile") || seq(key, "tisb_other")) sv_pos[2] += v;
                    else if (seq(key, "mlat")) sv_pos[3] += v;
                    else sv_pos[4] += v;
                }
            } else js_skip(&j);
        }
    }
}

/* live table: furthest aircraft, the statistics series, FIS-B rate */
static void stats_update(double now) {
    static double last_sample;
    if (have_rx)
        for (int i = 0; i < nac; i++) {
            ac_t *a = &acs[i];
            if (!a->has_pos || now - a->pos_ms > 5000) continue;
            double d = gc_dist_nm(rx_lat, rx_lon, a->lat, a->lon);
            if (d > far_nm && d < 600) { far_nm = d; scpy(far_name, a->flight[0] ? a->flight : a->hex, sizeof(far_name)); }
        }
    if (json_now > 0 && json_now - last_sample >= 30) { last_sample = json_now; st_put(json_now, (float)pos_ac, (float)msg_rate); }
    if (fisb_on && now - fisb_prev_ms >= 60000) {
        if (fisb_prev_ms > 0) fisb_rate = (fisb_uplinks - fisb_prev) * 60000.0 / (now - fisb_prev_ms);
        fisb_prev = fisb_uplinks; fisb_prev_ms = now;
    }
}

static void sparkline(float x0, float y0, float w, float h, int rate, const char *title) {
    float u = V.dpr;
    int f = font_pick(0, 10.5f * u);
    fill_rect(FB, V.W, V.H, (int)x0, (int)y0, (int)(x0 + w), (int)(y0 + h), RGB(240, 243, 249), 1);
    double t1 = json_now > 0 ? json_now : (st_n ? st_t[st_n - 1] : 0), t0 = t1;
    float mx = 1;
    for (int i = 0; i < st_n; i++) { float v = rate ? st_rate[i] : st_ac[i]; if (v < 0) continue; if (st_t[i] < t0) t0 = st_t[i]; mx = MAX(mx, v); }
    static float pts[2 * ST_N];
    int n = 0;
    if (t1 - t0 >= 60)
        for (int i = 0; i < st_n; i++) {
            float v = rate ? st_rate[i] : st_ac[i];
            if (v < 0) continue;
            pts[2 * n] = x0 + (float)((st_t[i] - t0) / (t1 - t0)) * w;
            pts[2 * n + 1] = y0 + h - 2 * u - v / mx * (h - 6 * u);
            n++;
        }
    if (n >= 2) { acc_stroke(&ACC, pts, n, 0, 1.4f * u, 0); acc_fill(&ACC, FB, rate ? RGB(40, 120, 70) : RGB(40, 80, 170), 1); }
    char t[64]; sb_t b; sb_init(&b, t, sizeof(t));
    sb_s(&b, title); sb_s(&b, "  max "); sb_thou(&b, (s64)(mx + 0.5f));
    if (t1 - t0 >= 60) { sb_s(&b, "  last "); sb_i(&b, (s64)((t1 - t0) / 60 + 0.5)); sb_s(&b, " min"); }
    draw_text(FB, V.W, V.H, f, x0 + 4 * u, y0 + fonts[f].ascent + 2 * u, t, RGB(60, 65, 85), 1);
}

static float stats_y0, st_x0, st_y0, st_x1, st_y1, st_tab_x0, st_tab_x1, st_tab_y1;   /* st_tab: the other tab's title */
static int stats_tab;   /* 0 statistics, 1 seen today */
static void draw_seen(double now);
static void draw_stats(double now) {
    stats_y0 = V.H; st_x1 = 0;
    if (!show_stats) return;
    if (stats_tab == 1) { draw_seen(now); return; }
    if (!stats_state || now - stats_ms > 60000) { stats_state = 1; stats_ms = now; request(F_STATS, 0, "data/stats.json", 1); }
    float u = V.dpr, pad = 10 * u, w = MIN(440 * u, V.W - 20 * u), lh = 16 * u, h = 0;
    int fn = font_pick(0, 12 * u), fb = font_pick(1, 13 * u);
    char lines_s[10][96]; int nl = 0; sb_t b;
#define SL() (sb_init(&b, lines_s[nl], sizeof(lines_s[0])), nl++, &b)
    sb_t *p = SL(); sb_i(p, total_ac); sb_s(p, " aircraft, "); sb_i(p, pos_ac); sb_s(p, " with positions, "); sb_f(p, msg_rate, msg_rate < 100 ? 1 : 0); sb_s(p, " msg/s");
    if (sv_msgs > 0) {
        p = SL(); sb_s(p, "Positions a minute: ADS-B "); sb_thou(p, (s64)sv_pos[0]);
        if (sv_pos[1] > 0) { sb_s(p, ", ADS-R "); sb_thou(p, (s64)sv_pos[1]); }
        if (sv_pos[2] > 0) { sb_s(p, ", TIS-B "); sb_thou(p, (s64)sv_pos[2]); }
        if (sv_pos[3] > 0) { sb_s(p, ", MLAT "); sb_thou(p, (s64)sv_pos[3]); }
        p = SL(); sb_s(p, "Furthest: "); fmt_dist(p, sv_range[0], 0); sb_s(p, " last minute, "); fmt_dist(p, sv_range[1], 0);
        sb_s(p, " in 15 min, "); fmt_dist(p, sv_range[2], 0); sb_c(p, ' '); sb_s(p, dist_unit()); sb_s(p, " since start");
        if (sv_start > 0 && json_now > sv_start) {
            p = SL(); sb_s(p, "Decoder running "); double hrs = (json_now - sv_start) / 3600;
            if (hrs >= 48) { sb_i(p, (s64)(hrs / 24)); sb_s(p, " days"); } else { sb_f(p, hrs, 1); sb_s(p, " hours"); }
        }
    } else if (stats_state == 3) { p = SL(); sb_s(p, "data/stats.json is not available"); }
    if (far_name[0]) { p = SL(); sb_s(p, "Furthest aircraft this visit: "); sb_s(p, far_name); sb_s(p, ", "); fmt_dist(p, far_nm, 1); sb_c(p, ' '); sb_s(p, dist_unit()); }
    if (fisb_on) { p = SL(); sb_s(p, "FIS-B uplinks "); sb_thou(p, fisb_uplinks); if (fisb_prev_ms > 0) { sb_s(p, ", "); sb_i(p, (s64)(fisb_rate + 0.5)); sb_s(p, " a minute"); } }
    { double t0, t1; rp_range(&t0, &t1); if (t1 > t0) { p = SL(); sb_s(p, "Replay holds "); sb_i(p, (s64)((t1 - t0) / 60)); sb_s(p, " min, "); sb_thou(p, rp_total); sb_s(p, " positions"); } }
    if (agg_state == 2 && agg_total > 0) {
        p = SL(); sb_s(p, agg_source[0] ? agg_source : "Aggregator"); sb_s(p, " within "); fmt_dist(p, agg_radius, 0); sb_c(p, ' '); sb_s(p, dist_unit());
        sb_s(p, ": "); sb_i(p, agg_total); sb_s(p, ", heard here "); sb_i(p, agg_here); sb_s(p, " ("); sb_i(p, (s64)(100.0 * agg_here / agg_total + 0.5)); sb_s(p, "%)");
        if (agg_only > 0) { sb_s(p, ", "); sb_i(p, agg_only); sb_s(p, " only here"); }
    }
#undef SL
    float chart = 46 * u;
    h = 26 * u + nl * lh + 2 * (chart + 6 * u) + 8 * u;
    float x0 = pad, y1 = V.H - 40 * u, y0 = y1 - h;
    if (y0 < info_y1 + 8 * u) return;   /* no room */
    stats_y0 = y0;
    panel(x0, y0, x0 + w, y1);
    st_x0 = x0; st_y0 = y0; st_x1 = x0 + w; st_y1 = y1;
    draw_text(FB, V.W, V.H, fb, x0 + pad, y0 + 18 * u, "Statistics", RGB(25, 35, 70), 1);
    {   /* the other tab */
        int fl = font_pick(0, 12 * u);
        float tx = x0 + pad + text_width(fb, "Statistics") + 16 * u;
        draw_text(FB, V.W, V.H, fl, tx, y0 + 18 * u, "Seen today", RGB(40, 80, 170), 1);
        st_tab_x0 = tx - 4 * u; st_tab_x1 = tx + text_width(fl, "Seen today") + 6 * u; st_tab_y1 = y0 + 24 * u;
    }
    float y = y0 + 26 * u;
    for (int i = 0; i < nl; i++, y += lh) draw_text(FB, V.W, V.H, fn, x0 + pad, y + 12 * u, lines_s[i], RGB(35, 40, 55), 1);
    y += 4 * u;
    sparkline(x0 + pad, y, w - 2 * pad, chart, 0, "Aircraft with positions"); y += chart + 6 * u;
    sparkline(x0 + pad, y, w - 2 * pad, chart, 1, "Messages a second");
}

/* ---- traffic replay bar ------------------------------------------------------- */
static float rb_x0, rb_y0, rb_x1, rb_y1, rb_tx0, rb_tx1, rb_sx0, rb_lx0;
static int rb_drag;
static void draw_replay_bar(void) {
    rb_x1 = 0;
    if (!rp_on) return;
    double t0, t1;
    rp_range(&t0, &t1);
    float u = V.dpr, right = show_list > 0 && !compact && sb_x0 > 560 * u ? sb_x0 : V.W, w = MIN(560 * u, right - 20 * u), h = 34 * u;
    rb_x0 = (right - w) / 2; rb_x1 = rb_x0 + w; rb_y1 = V.H - 42 * u; rb_y0 = rb_y1 - h;
    panel(rb_x0, rb_y0, rb_x1, rb_y1);
    float cy = (rb_y0 + rb_y1) / 2, bx = rb_x0 + 12 * u;
    u32 blue = RGB(40, 80, 170);
    if (rp_playing) {
        fill_rect(FB, V.W, V.H, (int)bx, (int)(cy - 6 * u), (int)(bx + 4 * u), (int)(cy + 6 * u), blue, 1);
        fill_rect(FB, V.W, V.H, (int)(bx + 8 * u), (int)(cy - 6 * u), (int)(bx + 12 * u), (int)(cy + 6 * u), blue, 1);
    } else {
        float tri[6] = { bx, cy - 7 * u, bx + 12 * u, cy, bx, cy + 7 * u };
        acc_poly(&ACC, tri, 3); acc_fill(&ACC, FB, blue, 1);
    }
    int f = font_pick(0, 12 * u), fb = font_pick(1, 12 * u);
    rb_lx0 = rb_x1 - 46 * u;        /* "Live" */
    rb_sx0 = rb_lx0 - 44 * u;       /* speed */
    float tw = text_width(f, "00:00:00Z  -000 min");
    rb_tx0 = rb_x0 + 36 * u; rb_tx1 = rb_sx0 - tw - 18 * u;
    if (rb_tx1 < rb_tx0 + 60 * u) rb_tx1 = rb_tx0 + 60 * u;
    fill_rect(FB, V.W, V.H, (int)rb_tx0, (int)(cy - 1.5f * u), (int)rb_tx1, (int)(cy + 1.5f * u), RGB(170, 175, 190), 1);
    float k = t1 > t0 ? (float)((rp_t - t0) / (t1 - t0)) : 1;
    float kx = rb_tx0 + (rb_tx1 - rb_tx0) * CLAMP(k, 0, 1);
    fill_rect(FB, V.W, V.H, (int)rb_tx0, (int)(cy - 1.5f * u), (int)kx, (int)(cy + 1.5f * u), blue, 1);
    acc_disc(&ACC, kx, cy, 6 * u, 16); acc_fill(&ACC, FB, blue, 1);
    char t[48]; sb_t b; sb_init(&b, t, sizeof(t));
    fmt_utc(&b, rp_t * 1000, 0);
    sb_s(&b, "  -"); sb_i(&b, (s64)((t1 - rp_t) / 60 + 0.5)); sb_s(&b, " min");
    draw_text(FB, V.W, V.H, f, rb_tx1 + 10 * u, cy + fonts[f].ascent / 2.0f - u, t, RGB(30, 35, 55), 1);
    sb_init(&b, t, sizeof(t)); sb_c(&b, 'x'); sb_i(&b, rp_speeds[rp_speed_i]);
    fill_rect(FB, V.W, V.H, (int)rb_sx0, (int)(rb_y0 + 6 * u), (int)(rb_lx0 - 4 * u), (int)(rb_y1 - 6 * u), RGB(228, 233, 245), 1);
    draw_text(FB, V.W, V.H, fb, rb_sx0 + (rb_lx0 - 4 * u - rb_sx0 - text_width(fb, t)) / 2, cy + fonts[fb].ascent / 2.0f - u, t, blue, 1);
    fill_rect(FB, V.W, V.H, (int)rb_lx0, (int)(rb_y0 + 6 * u), (int)(rb_x1 - 6 * u), (int)(rb_y1 - 6 * u), RGB(200, 40, 40), 1);
    draw_text(FB, V.W, V.H, fb, rb_lx0 + (rb_x1 - 6 * u - rb_lx0 - text_width(fb, "Live")) / 2, cy + fonts[fb].ascent / 2.0f - u, "Live", RGB(255, 255, 255), 1);
}
static int replay_inside(float x, float y) { return rb_x1 > 0 && x >= rb_x0 && x < rb_x1 && y >= rb_y0 && y < rb_y1; }
static void replay_seek(float x) {
    double t0, t1;
    rp_range(&t0, &t1);
    float k = CLAMP((x - rb_tx0) / (rb_tx1 - rb_tx0), 0, 1);
    rp_t = t0 + (t1 - t0) * k;
}
/* down: 1 on pointer down (a press on the track starts a drag) */
static void replay_press(float x, int down) {
    if (x >= rb_lx0) { if (!down) { rp_on = 0; rp_playing = 0; } return; }
    if (x >= rb_sx0) { if (!down) rp_speed_i = (rp_speed_i + 1) % (int)(sizeof(rp_speeds) / sizeof(rp_speeds[0])); return; }
    if (x >= rb_tx0 - 8 * V.dpr && x <= rb_tx1 + 8 * V.dpr) { if (down) { rb_drag = 1; replay_seek(x); } return; }
    if (x < rb_tx0 && !down) {
        double t0, t1; rp_range(&t0, &t1);
        if (!rp_playing && rp_t >= t1 - 1) rp_t = t0;   /* at the end: from the start */
        rp_playing = !rp_playing; rp_tick_ms = now_ms;
    }
}

/* ---- shareable URL: view, selection and layers in the address bar ---------------- */
static char url_last[200];
static double url_ms;
static void url_update(double now) {
    if (now - url_ms < 1000 || (dragging && moved)) return;
    url_ms = now;
    char t[200]; sb_t b; sb_init(&b, t, sizeof(t));
    sb_s(&b, "lat="); sb_f(&b, merc_lat(V.cy), 4); sb_s(&b, "&lon="); sb_f(&b, merc_lon(V.cx), 4); sb_s(&b, "&zoom="); sb_f(&b, V.z, 1);
    if (selected_addr) {
        const ac_t *a = ac_find(selected_addr);
        if (a) { sb_s(&b, "&icao="); sb_s(&b, a->hex[0] == '~' ? a->hex + 1 : a->hex); }
    }
    sb_s(&b, "&ov="); sb_i(&b, map_layers);
    if (fisb_on) { sb_s(&b, "&fw="); sb_i(&b, fisb_layers); }
    sb_s(&b, "&dk="); sb_i(&b, dark_map); sb_s(&b, "&rr="); sb_i(&b, ring_step);
    if (show_board && bd_pin_id[0]) { sb_s(&b, "&airport="); sb_s(&b, bd_pin_id); }
    if (seq(t, url_last)) return;
    scpy(url_last, t, sizeof(url_last));
    js_page(0, t, b.n);
}

/* the Seen today tab: counts of aircraft, types and operators, and the interesting ones */
static void draw_seen(double now) {
    float u = V.dpr, pad = 10 * u, w = MIN(440 * u, V.W - 20 * u), lh = 16 * u;
    if (seen_state == 0 || (seen_state == 2 && now - seen_ms > 60000) || (seen_state == 3 && now - seen_ms > 300000)) {
        seen_state = 1; seen_ms = now; request(F_SEEN, 0, "extras/seen.json", 1);
    }
    if (seen_state != 2) seen_local();
    int fn = font_pick(0, 12 * u), fb = font_pick(1, 13 * u), fs = font_pick(0, 11.5f * u);
    static char ln[16][110]; int nl = 0; sb_t b;
#define SN() (sb_init(&b, ln[nl], sizeof(ln[0])), nl++, &b)
    sb_t *p = SN();
    sb_i(p, seen_total); sb_s(p, " aircraft ");
    if (seen_state == 2) { sb_s(p, "since midnight"); if (seen_day[0]) { sb_s(p, " ("); sb_s(p, seen_day); sb_c(p, ')'); } }
    else sb_s(p, "in this visit (the wasm1090-extras service counts the whole day)");
    for (int pass = 0; pass < 2; pass++) {
        int n = pass ? seen_ops_n : seen_types_n;
        if (!n) continue;
        p = SN(); sb_s(p, pass ? "Operators: " : "Types: ");
        for (int k = 0; k < n; k++) {
            if ((b.n > 96 || text_width(fn, ln[nl - 1]) > w - 2 * pad - 70 * u) && nl < 15) p = SN();   /* wrap to the panel */
            else if (k) sb_s(p, ", ");
            sb_s(p, pass ? seen_op[k] : seen_type[k]); sb_c(p, ' '); sb_i(p, pass ? seen_op_c[k] : seen_type_c[k]);
        }
    }
    int first_int = nl;
    for (int k = 0; k < seen_int_n && nl < 16; k++) {
        p = SN();
        if (seen_int[k].t > 0) { fmt_utc(p, seen_int[k].t * 1000, 0); sb_s(p, "  "); }
        sb_s(p, seen_int[k].flight); if (seen_int[k].type[0]) { sb_s(p, "  "); sb_s(p, seen_int[k].type); }
        sb_s(p, "  "); interest_text(p, seen_int[k].why);
        while (b.n > 4 && text_width(fs, ln[nl - 1]) > w - 2 * pad) { b.n--; ln[nl - 1][b.n] = 0; }   /* cut to the panel */
    }
#undef SN
    float h = 26 * u + nl * lh + (seen_int_n ? lh : 0) + 10 * u;
    float x0 = pad, y1 = V.H - 40 * u, y0 = y1 - h;
    if (y0 < info_y1 + 8 * u) { y0 = info_y1 + 8 * u; }
    stats_y0 = y0;
    panel(x0, y0, x0 + w, y1);
    st_x0 = x0; st_y0 = y0; st_x1 = x0 + w; st_y1 = y1;
    int fl = font_pick(0, 12 * u);
    draw_text(FB, V.W, V.H, fl, x0 + pad, y0 + 18 * u, "Statistics", RGB(40, 80, 170), 1);
    st_tab_x0 = x0; st_tab_x1 = x0 + pad + text_width(fl, "Statistics") + 6 * u; st_tab_y1 = y0 + 24 * u;
    draw_text(FB, V.W, V.H, fb, st_tab_x1 + 10 * u, y0 + 18 * u, "Seen today", RGB(25, 35, 70), 1);
    float y = y0 + 26 * u;
    for (int i = 0; i < nl && y + lh < y1; i++) {
        if (i == first_int) { draw_text(FB, V.W, V.H, font_pick(1, 12 * u), x0 + pad, y + 12 * u, "Interesting", RGB(140, 95, 0), 1); y += lh; }
        draw_text(FB, V.W, V.H, i >= first_int ? fs : fn, x0 + pad, y + 12 * u, ln[i], i >= first_int ? RGB(70, 55, 20) : RGB(35, 40, 55), 1);
        y += lh;
    }
}
static int stats_inside(float x, float y) { return st_x1 > 0 && x >= st_x0 && x < st_x1 && y >= st_y0 && y < st_y1; }
static void stats_click(float x, float y) {
    if (y < st_tab_y1 && x >= st_tab_x0 && x < st_tab_x1) stats_tab = !stats_tab;
}
