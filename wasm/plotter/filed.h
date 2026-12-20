/* The selected aircraft's filed route and the fixes ahead, from the FAA (FAA SWIM,
 * through the tar1090x-extras service): extras/routes/<first two hex characters>.json,
 *
 *   {"aircraft": {"<hex>": [callsign, "KBNA.KRSTA4.OLSIE..IIU..KORD/2241", [["OLSIE", eta], ...]], ...}}
 *
 * The FAA sends the fixes by name only, with its estimated time at each; they go
 * in the info panel as text. Without the service (or SWIM) the files are 404s
 * and the panel is as before. */

#define FR_WP 24
static char fr_cs[10], fr_rt[200];
static struct { char fix[8]; double t; } fr_wp[FR_WP];
static int fr_nwp, fr_state;   /* 0 not asked, 1 asked, 2 have it, 3 none */
static u32 fr_addr;
static double fr_ms;

static void filed_pump(void) {
    if (selected_addr != fr_addr) { fr_addr = selected_addr; fr_state = 0; fr_nwp = 0; fr_rt[0] = fr_cs[0] = 0; }
    if (!fr_addr || fr_state == 1 || !swf_count) return;
    const ac_t *a = ac_find(fr_addr);
    if (!a || a->hex[0] == '~' || !a->hex[1]) return;
    /* the fixes ahead change as it flies: every 2 minutes; a 404 only means none for this group of aircraft */
    if (fr_state == 0 || now_ms - fr_ms > 120000) {
        char url[48]; sb_t b; sb_init(&b, url, sizeof(url));
        sb_s(&b, "extras/routes/"); sb_c(&b, a->hex[0]); sb_c(&b, a->hex[1]); sb_s(&b, ".json");
        fr_state = 1; fr_ms = now_ms;
        request(F_FILED, fr_addr, url, 1);
    }
}

static void filed_loaded(u32 addr, const char *buf, u32 len, int ok) {
    if (addr != fr_addr) return;
    if (!ok) { fr_state = 3; return; }
    fr_state = 2; fr_nwp = 0; fr_rt[0] = fr_cs[0] = 0;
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
                else js_skip(&j);
                idx++;
            }
        }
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
