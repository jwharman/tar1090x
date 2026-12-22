/* The selected aircraft's recent flights here, from the wasm1090-extras
 * service: extras/history/<first two hex characters>.json,
 *
 *   {"days": 30, "aircraft": {"<hex>": [[first seen, last seen, callsign, from, to], ...], ...}}
 *
 * newest first. A flight is a stretch of reception with gaps under 20 minutes
 * and one callsign; from and to are the FAA flight plan's when FAA SWIM is set
 * up. They go in the info panel under the aircraft's details; a click on them
 * opens all of its flights in the flight log page (log.html). Without the
 * service the files are 404s and the panel is as before. */

typedef struct { double t0, t1; char flight[10], from[5], to[5]; } lb_seg_t;
#define LB_N 6
static lb_seg_t lb[LB_N];
static int lb_n, lb_total, lb_days, lb_state;   /* lb_state: 0 not asked, 1 asked, 2 have it, 3 none */
static u32 lb_addr;
static double lb_ms, lb_missing_ms;

static void logbook_pump(void) {
    if (selected_addr != lb_addr) { lb_addr = selected_addr; lb_n = lb_total = 0; lb_state = 0; }
    if (!lb_addr || lb_state == 1) return;
    const ac_t *a = ac_find(lb_addr);
    if (!a || a->hex[0] == '~' || !a->hex[1]) return;
    if (lb_missing_ms > 0 && now_ms - lb_missing_ms < 600000) return;   /* no service: ask again in 10 minutes */
    if (lb_state == 0 || now_ms - lb_ms > 600000) {
        char url[48]; sb_t b; sb_init(&b, url, sizeof(url));
        sb_s(&b, "extras/history/"); sb_c(&b, a->hex[0]); sb_c(&b, a->hex[1]); sb_s(&b, ".json");
        lb_state = 1; lb_ms = now_ms;
        request(F_LOGBOOK, lb_addr, url, 1);
    }
}

static void logbook_loaded(u32 addr, const char *buf, u32 len, int ok) {
    if (addr != lb_addr) return;
    if (!ok) { lb_state = 3; lb_missing_ms = now_ms; return; }
    lb_missing_ms = 0; lb_state = 2; lb_n = lb_total = 0;
    const ac_t *a = ac_find(addr);
    if (!a) return;
    js_t j; char key[16]; int f1 = 1;
    js_init(&j, buf, len);
    if (!js_eat(&j, '{')) return;
    while (js_member(&j, &f1, key, sizeof(key))) {
        if (seq(key, "days") && js_peek(&j) != 'n') { lb_days = (int)js_num(&j); continue; }
        if (!seq(key, "aircraft") || !js_eat(&j, '{')) { js_skip(&j); continue; }
        int f2 = 1;
        while (js_member(&j, &f2, key, sizeof(key))) {
            if (!seq(key, a->hex) || !js_eat(&j, '[')) { js_skip(&j); continue; }
            int f3 = 1;
            while (js_elem(&j, &f3)) {
                if (!js_eat(&j, '[')) { js_skip(&j); continue; }
                lb_seg_t s; zero_bytes(&s, sizeof(s));
                int f4 = 1, idx = 0;
                while (js_elem(&j, &f4)) {
                    int c = js_peek(&j);
                    if (c == 'n') js_skip(&j);
                    else if (idx == 0 && c != '"') s.t0 = js_num(&j);
                    else if (idx == 1 && c != '"') s.t1 = js_num(&j);
                    else if (idx == 2 && c == '"') js_str(&j, s.flight, sizeof(s.flight));
                    else if (idx == 3 && c == '"') js_str(&j, s.from, sizeof(s.from));
                    else if (idx == 4 && c == '"') js_str(&j, s.to, sizeof(s.to));
                    else js_skip(&j);
                    idx++;
                }
                lb_total++;
                if (lb_n < LB_N && s.t0 > 0) lb[lb_n++] = s;
            }
        }
    }
}

/* all of the aircraft's flights in the flight log, in a new tab */
static void logbook_open(void) {
    const ac_t *a = ac_find(selected_addr);
    if (!a || !a->hex[0] || a->hex[0] == '~') return;
    char t[48]; sb_t b; sb_init(&b, t, sizeof(t)); sb_s(&b, "log.html?ac="); sb_s(&b, a->hex); sb_s(&b, "&when=all");
    js_page(4, t, b.n);
}

/* line i of the history for the info panel: 0 the heading, then one per flight; 0 when there are no more */
static int logbook_text(int i, int max, sb_t *b) {
    if (lb_state != 2 || !lb_n || selected_addr != lb_addr) return 0;
    int shown = MIN(lb_n, max);
    if (i == 0) {
        sb_s(b, "Seen here: "); sb_i(b, lb_total); sb_s(b, lb_total == 1 ? " flight" : " flights");
        if (lb_days) { sb_s(b, " in "); sb_i(b, lb_days); sb_s(b, " days"); }
        sb_s(b, "  [ Log ]");
        return 1;
    }
    if (i > shown) return 0;
    const lb_seg_t *s = &lb[i - 1];
    fmt_utc(b, s->t0 * 1000, 1); sb_c(b, '-');
    if (json_now > 0 && json_now - s->t1 < 120) sb_s(b, "now"); else fmt_utc(b, s->t1 * 1000, 0);
    if (s->flight[0]) { sb_s(b, "  "); sb_s(b, s->flight); }
    if (s->from[0] || s->to[0]) { sb_s(b, "  "); sb_s(b, s->from[0] ? s->from : "?"); sb_s(b, " - "); sb_s(b, s->to[0] ? s->to : "?"); }
    return 1;
}
