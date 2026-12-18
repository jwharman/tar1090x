/* Aircraft list sidebar, the Options panel and saved settings. */


/* ---- saved settings ------------------------------------------------------- */
/* one line "k=v&k=v" kept by the loader in localStorage, given back as config settings= */
static void settings_save(void) {
    char t[160]; sb_t b; sb_init(&b, t, sizeof(t));
    sb_s(&b, "lf="); sb_i(&b, label_fields);
    sb_s(&b, "&lb="); sb_i(&b, show_labels);
    sb_s(&b, "&tr="); sb_i(&b, show_all_trails);
    sb_s(&b, "&tb="); sb_i(&b, hide_tisb);
    sb_s(&b, "&rt="); sb_i(&b, routes_on);
    sb_s(&b, "&hm="); sb_i(&b, hist_minutes);
    sb_s(&b, "&ls="); sb_i(&b, show_list);
    sb_s(&b, "&so="); sb_i(&b, list_sort);
    sb_s(&b, "&sd="); sb_i(&b, list_desc);
    sb_s(&b, "&fw="); sb_i(&b, fisb_layers);
    sb_s(&b, "&fa="); sb_i(&b, fisb_alt);
    sb_s(&b, "&dk="); sb_i(&b, dark_map);
    sb_s(&b, "&rr="); sb_i(&b, ring_step);
    sb_s(&b, "&v=2");
    sb_s(&b, "&ld="); sb_i(&b, lead_s);
    js_store(t, b.n);
}

/* v=2 marks settings saved since the map turned dark by default: an older
 * dk=0 was only the old default, so it is not kept */
static void settings_load(const char *s) {
    int dk = -1, ver = 1;
    while (*s) {
        char k[4] = ""; int n = 0;
        while (*s && *s != '=' && *s != '&') { if (n < 3) k[n++] = *s; s++; }
        k[n] = 0;
        double v = 0; int neg = 0, has = 0;
        if (*s == '=') {
            s++;
            if (*s == '-') { neg = 1; s++; }
            while (*s >= '0' && *s <= '9') { v = v * 10 + (*s++ - '0'); has = 1; }
        }
        while (*s && *s != '&') s++;
        if (*s == '&') s++;
        if (!has) continue;
        int i = (int)(neg ? -v : v);
        if (seq(k, "lf")) label_fields = (u32)i & 511;
        else if (seq(k, "lb")) show_labels = CLAMP(i, -1, 1);
        else if (seq(k, "tr")) show_all_trails = !!i;
        else if (seq(k, "tb")) hide_tisb = !!i;
        else if (seq(k, "rt")) routes_on = !!i;
        else if (seq(k, "hm")) hist_minutes = CLAMP(i, 0, 240);
        else if (seq(k, "ls")) show_list = !!i;
        else if (seq(k, "so")) list_sort = i;
        else if (seq(k, "sd")) list_desc = !!i;
        else if (seq(k, "fw")) fisb_layers = (u32)i & 511;
        else if (seq(k, "fa")) { if (i >= 2000 && i <= 24000 && i % 2000 == 0) fisb_alt = i; }
        else if (seq(k, "dk")) dk = (int)i;
        else if (seq(k, "v")) ver = (int)i;
        else if (seq(k, "rr")) { if (i == 0 || i == 10 || i == 25 || i == 50 || i == 100) ring_step = (int)i; }
        else if (seq(k, "ld")) { if (i == 0 || i == 30 || i == 60 || i == 120 || i == 180) lead_s = i; }
    }
    if (dk >= 0 && (ver >= 2 || dk)) dark_map = !!dk;
}

/* ---- columns -------------------------------------------------------------- */
enum { C_CS, C_REG, C_TYPE, C_ROUTE, C_ALT, C_SPD, C_HDG, C_VS, C_DIST, C_SQK, C_SEEN, NCOL };
typedef struct { const char *title; u8 w, right, drop; } col_t;
/* drop: the order columns are left out in when the sidebar is narrow (higher first) */
static const col_t cols[NCOL] = {
    { "Callsign", 76, 0, 0 }, { "Reg", 66, 0, 7 }, { "Type", 42, 0, 2 }, { "Route", 104, 0, 3 },
    { "Alt ft", 54, 1, 1 }, { "Spd", 38, 1, 4 }, { "Hdg", 42, 1, 5 }, { "V/S", 54, 1, 6 },
    { "Dist", 48, 1, 8 }, { "Sqk", 40, 0, 9 }, { "Seen", 44, 1, 10 },
};
static u8 col_on[NCOL];
static float col_x[NCOL];
static u16 list_rows[MAX_AC];
static int list_n;
static float sb_x0, sb_y0, sb_x1, sb_y1, sb_head_y1, sb_row_h;
static int sb_visible_rows, hover_row = -1;
static int list_dragging;
static double list_drag_y;

static int sb_inside(float x, float y) { return show_list && x >= sb_x0 && x < sb_x1 && y >= sb_y0 && y < sb_y1; }

static void sidebar_layout(void) {
    float u = V.dpr;
    float top = 48 * u, bottom = V.H - 40 * u;
    float want = 0;
    for (int c = 0; c < NCOL; c++) { col_on[c] = 1; want += cols[c].w; }
    float maxw = MIN(V.W * 0.55f, V.W - 300 * u) / u - 24;
    for (int d = 10; d >= 1 && want > maxw; d--)
        for (int c = 0; c < NCOL; c++) if (cols[c].drop == d && col_on[c]) { col_on[c] = 0; want -= cols[c].w; }
    float w = (want + 24) * u;
    sb_x1 = V.W - 10 * u; sb_x0 = sb_x1 - w;
    sb_y0 = top; sb_y1 = MAX(top + 80 * u, bottom);
    sb_row_h = 17 * u;
    sb_head_y1 = sb_y0 + 30 * u + sb_row_h;
    sb_visible_rows = MAX(1, (int)((sb_y1 - sb_head_y1 - 6 * u) / sb_row_h));
    float x = sb_x0 + 12 * u;
    for (int c = 0; c < NCOL; c++) if (col_on[c]) { col_x[c] = x; x += cols[c].w * u; }
}

static int ac_listed(const ac_t *a, double now) {
    return now - a->present_ms < 30000 && now - a->seen_ms < 60000
        && !(hide_tisb && ac_is_tisb(a) && a->addr != selected_addr);
}

/* sort keys: numbers, or names compared as text; missing values go last */
static double col_num(const ac_t *a, int c, double now, int *missing) {
    *missing = 0;
    switch (c) {
    case C_ALT: if (a->ground) return -1; if (a->has_alt) return a->alt; break;
    case C_SPD: if (a->has_gs) return a->gs; break;
    case C_HDG: if (a->has_track) return a->track; break;
    case C_VS: if (a->has_rate && !a->ground) return a->rate; break;
    case C_DIST: if (a->has_pos && have_rx) return gc_dist_nm(rx_lat, rx_lon, a->lat, a->lon); break;
    case C_SEEN: return now - a->seen_ms;
    }
    *missing = 1;
    return 0;
}
static const char *col_text(const ac_t *a, int c) {
    switch (c) {
    case C_CS: return a->flight[0] ? a->flight : "";
    case C_REG: return a->reg;
    case C_TYPE: return a->type;
    case C_ROUTE: return route_of(a);
    case C_SQK: return a->squawk;
    }
    return 0;
}
static int icmp(const char *a, const char *b) {
    while (*a && upper(*a) == upper(*b)) { a++; b++; }
    return (int)(u8)upper(*a) - (int)(u8)upper(*b);
}
static int row_cmp(const ac_t *a, const ac_t *b, double now) {
    int c = list_sort, r = 0;
    const char *ta = col_text(a, c);
    if (ta) {
        const char *tb = col_text(b, c);
        if (c == C_CS) { if (!ta[0]) ta = a->hex; if (!tb[0]) tb = b->hex; }
        if (!ta[0] || !tb[0]) return !ta[0] - !tb[0];   /* empty last either way */
        r = icmp(ta, tb);
    } else {
        int ma, mb;
        double va = col_num(a, c, now, &ma), vb = col_num(b, c, now, &mb);
        if (ma || mb) return ma - mb;
        r = va < vb ? -1 : va > vb;
    }
    if (!r) return a->addr < b->addr ? -1 : a->addr > b->addr;
    return list_desc ? -r : r;
}

static void list_build(double now) {
    list_n = 0;
    for (int i = 0; i < nac; i++) if (ac_listed(&acs[i], now)) list_rows[list_n++] = (u16)i;
    /* shell sort */
    for (int gap = list_n / 2; gap > 0; gap /= 2)
        for (int i = gap; i < list_n; i++) {
            u16 v = list_rows[i];
            int k = i;
            while (k >= gap && row_cmp(&acs[list_rows[k - gap]], &acs[v], now) > 0) { list_rows[k] = list_rows[k - gap]; k -= gap; }
            list_rows[k] = v;
        }
    int maxs = MAX(0, list_n - sb_visible_rows);
    if (list_scroll > maxs) list_scroll = maxs;
    if (list_scroll < 0) list_scroll = 0;
}

static void cell_text(sb_t *b, const ac_t *a, int c, double now) {
    switch (c) {
    case C_CS: sb_s(b, a->flight[0] ? a->flight : a->hex); break;
    case C_ALT: if (a->ground) sb_s(b, "ground"); else if (a->has_alt) sb_thou(b, (s64)a->alt); break;
    case C_SPD: if (a->has_gs) sb_i(b, (s64)(a->gs + 0.5f)); break;
    case C_HDG: if (a->has_track) { sb_i(b, (s64)(a->track + 0.5f) % 360); sb_c(b, (char)0xb0); } break;
    case C_VS: if (a->has_rate && !a->ground) { if (a->rate > 0) sb_c(b, '+'); sb_thou(b, (s64)a->rate); } break;
    case C_DIST: if (a->has_pos && have_rx) sb_f(b, gc_dist_nm(rx_lat, rx_lon, a->lat, a->lon), 1); break;
    case C_SEEN: sb_i(b, (s64)MAX(0, (now - a->seen_ms) / 1000)); break;
    default: { const char *t = col_text(a, c); if (t) sb_s(b, t); }
    }
}

/* text cut to fit w with no ellipsis glyph in the font: trailing '.' */
static void draw_cell(int f, float x, float y, float w, int right, const char *t, u32 col) {
    char buf[48]; scpy(buf, t, sizeof(buf));
    int n = slen(buf);
    while (n > 1 && text_width(f, buf) > w) buf[--n] = 0;
    if (n < slen(t) && n > 1) buf[n - 1] = '.';
    float tw = text_width(f, buf);
    draw_text(FB, V.W, V.H, f, right ? x + w - tw : x, y, buf, col, 1);
}

static void draw_sidebar(double now) {
    if (!show_list) return;
    sidebar_layout();
    list_build(now);
    float u = V.dpr;
    int ft = font_pick(1, 14 * u), fh = font_pick(1, 11.5f * u), fr = font_pick(0, 12 * u);
    panel(sb_x0, sb_y0, sb_x1, sb_y1);
    char t[64]; sb_t b; sb_init(&b, t, sizeof(t));
    sb_i(&b, list_n); sb_s(&b, list_n == 1 ? " aircraft" : " aircraft");
    if (routes_on && routes_url[0]) { sb_s(&b, "   routes "); sb_i(&b, routes_known); }
    draw_text(FB, V.W, V.H, ft, sb_x0 + 12 * u, sb_y0 + 20 * u, t, RGB(25, 35, 70), 1);
    if (hist_state == 1 || hist_state == 2) {
        sb_init(&b, t, sizeof(t));
        sb_s(&b, "loading history ");
        sb_i(&b, hist_next); sb_c(&b, '/'); sb_i(&b, hist_n);
        float tw = text_width(fh, t);
        draw_text(FB, V.W, V.H, fh, sb_x1 - 12 * u - tw, sb_y0 + 20 * u, t, RGB(110, 115, 135), 1);
    }
    /* header */
    float hy = sb_y0 + 30 * u;
    fill_rect(FB, V.W, V.H, (int)(sb_x0 + u), (int)hy, (int)(sb_x1 - u), (int)(hy + sb_row_h), RGB(225, 230, 242), 1);
    for (int c = 0; c < NCOL; c++) {
        if (!col_on[c]) continue;
        float w = cols[c].w * u - 4 * u;
        sb_init(&b, t, sizeof(t)); sb_s(&b, cols[c].title);
        if (c == list_sort) sb_s(&b, list_desc ? " v" : " ^");
        draw_cell(fh, col_x[c], hy + 12.5f * u, w, cols[c].right, t, c == list_sort ? RGB(20, 60, 160) : RGB(40, 45, 70));
    }
    /* rows */
    float y = sb_head_y1 + 2 * u;
    for (int r = list_scroll; r < list_n && r < list_scroll + sb_visible_rows; r++) {
        ac_t *a = &acs[list_rows[r]];
        int sel = a->addr == selected_addr;
        if (sel) fill_rect(FB, V.W, V.H, (int)(sb_x0 + u), (int)y, (int)(sb_x1 - u), (int)(y + sb_row_h), RGB(40, 80, 170), 1);
        else if (r == hover_row) fill_rect(FB, V.W, V.H, (int)(sb_x0 + u), (int)y, (int)(sb_x1 - u), (int)(y + sb_row_h), RGB(232, 238, 250), 1);
        else if (r & 1) fill_rect(FB, V.W, V.H, (int)(sb_x0 + u), (int)y, (int)(sb_x1 - u), (int)(y + sb_row_h), RGB(244, 246, 250), 1);
        /* altitude colour chip in front of the callsign */
        if (a->has_pos) fill_rect(FB, V.W, V.H, (int)(sb_x0 + 4 * u), (int)(y + 4 * u), (int)(sb_x0 + 8 * u), (int)(y + sb_row_h - 4 * u), alt_color(ac_alt_key(a)), 1);
        u32 tc = sel ? RGB(255, 255, 255) : !a->has_pos ? RGB(130, 135, 150) : ac_is_tisb(a) ? C_TISB : RGB(25, 30, 45);
        if (!sel && (seq(a->squawk, "7700") || seq(a->squawk, "7600") || seq(a->squawk, "7500"))) tc = RGB(210, 0, 0);
        for (int c = 0; c < NCOL; c++) {
            if (!col_on[c]) continue;
            sb_init(&b, t, sizeof(t));
            cell_text(&b, a, c, now);
            if (t[0]) draw_cell(c == C_CS ? fh : fr, col_x[c], y + 12.5f * u, cols[c].w * u - 4 * u, cols[c].right, t, tc);
        }
        y += sb_row_h;
    }
    /* scroll bar */
    if (list_n > sb_visible_rows) {
        float th = sb_y1 - sb_head_y1 - 8 * u, h = MAX(16 * u, th * sb_visible_rows / list_n);
        float ty = sb_head_y1 + 4 * u + (th - h) * list_scroll / (list_n - sb_visible_rows);
        fill_rect(FB, V.W, V.H, (int)(sb_x1 - 6 * u), (int)ty, (int)(sb_x1 - 3 * u), (int)(ty + h), RGB(160, 168, 190), 1);
    }
}

/* the altitude chips again, after the dark-mode recolouring */
static void sidebar_chips(double now) {
    if (show_list <= 0) return;
    (void)now;
    float u = V.dpr, y = sb_head_y1 + 2 * u;
    for (int r = list_scroll; r < list_n && r < list_scroll + sb_visible_rows; r++, y += sb_row_h) {
        ac_t *a = &acs[list_rows[r]];
        if (a->has_pos) fill_rect(FB, V.W, V.H, (int)(sb_x0 + 4 * u), (int)(y + 4 * u), (int)(sb_x0 + 8 * u), (int)(y + sb_row_h - 4 * u), alt_color(ac_alt_key(a)), 1);
    }
}

static int sidebar_row_at(float y) {
    if (y < sb_head_y1 + 2 * V.dpr) return -1;
    int r = list_scroll + (int)((y - sb_head_y1 - 2 * V.dpr) / sb_row_h);
    return r < list_n && r < list_scroll + sb_visible_rows ? r : -1;
}

static void sidebar_scroll(int rows) {
    list_scroll += rows;
    int maxs = MAX(0, list_n - sb_visible_rows);
    list_scroll = CLAMP(list_scroll, 0, maxs);
    overlay_dirty = 1;
}

static void center_on(const ac_t *a) {
    if (!a->has_pos) return;
    if (V.z < 8) V.z = 8;
    view_update();
    /* centre in the part of the map the list does not cover */
    double sx = show_list > 0 ? sb_x0 / 2 : V.W / 2.0;
    V.cx = a->mx + (V.W / 2.0 - sx) / V.scale; V.cy = a->my;
    view_update();
    base_dirty = 1;
}

static void sidebar_click(float x, float y) {
    if (y >= sb_y0 + 30 * V.dpr && y < sb_head_y1) {   /* header: sort */
        for (int c = NCOL - 1; c >= 0; c--)
            if (col_on[c] && x >= col_x[c] - 4 * V.dpr) {
                if (list_sort == c) list_desc = !list_desc;
                else { list_sort = c; list_desc = c == C_ALT || c == C_SPD || c == C_SEEN ? 1 : 0; if (c == C_DIST) list_desc = 0; }
                settings_save();
                break;
            }
        overlay_dirty = 1;
        return;
    }
    int r = sidebar_row_at(y);
    if (r < 0) return;
    ac_t *a = &acs[list_rows[r]];
    if (a->addr == selected_addr) center_on(a);   /* second click: centre */
    else { selected_addr = a->addr; center_on(a); }
    overlay_dirty = 1;
}

/* ---- Options panel ---------------------------------------------------------- */
/* kind 0 heading, 1 label field, 2 routes, 3 history minutes, 4 labels mode,
 * 5 FIS-B layer, 6 icing/turbulence altitude, 7 dark map, 8 lead line seconds,
 * 9 range ring spacing.
 * Column 1's FIS-B rows show only with FIS-B on (fisb_on). */
typedef struct { const char *name; u8 kind, col; u32 val; } opt_t;
static const opt_t opts[] = {
    { "Aircraft labels", 0, 0, 0 },
    { "Automatic (by zoom)", 4, 0, (u32)-1 }, { "Always", 4, 0, 1 }, { "Off", 4, 0, 0 },
    { "Label fields", 0, 0, 0 },
    { "Callsign", 1, 0, LF_CALLSIGN }, { "Registration", 1, 0, LF_REG }, { "Aircraft type", 1, 0, LF_TYPE },
    { "Route", 1, 0, LF_ROUTE }, { "Altitude", 1, 0, LF_ALT }, { "Speed", 1, 0, LF_SPEED },
    { "Vertical rate", 1, 0, LF_VS }, { "Heading / track", 1, 0, LF_HDG }, { "Squawk", 1, 0, LF_SQUAWK },
    { "Routes", 0, 0, 0 },
    { "Look up flight routes", 2, 0, 0 },
    { "Trail history at page load", 0, 0, 0 },
    { "Off", 3, 0, 0 }, { "30 minutes", 3, 0, 30 }, { "1 hour", 3, 0, 60 }, { "2 hours", 3, 0, 120 },
    { "Map", 0, 1, 0 },
    { "Dark map", 7, 1, 0 },
    { "Range rings", 0, 1, 0 },
    { "Off", 9, 1, 0 }, { "Every 10 nm", 9, 1, 10 }, { "Every 25 nm", 9, 1, 25 }, { "Every 50 nm", 9, 1, 50 }, { "Every 100 nm", 9, 1, 100 },
    { "Lead lines (dotted)", 0, 1, 0 },
    { "Off", 8, 1, 0 }, { "30 seconds", 8, 1, 30 }, { "1 minute", 8, 1, 60 }, { "2 minutes", 8, 1, 120 }, { "3 minutes", 8, 1, 180 },
    { "FIS-B weather (UAT)", 0, 1, 0 },
    { "METAR / TAF stations", 5, 1, FL_METAR }, { "Pilot reports (PIREP)", 5, 1, FL_PIREP },
    { "NOTAM, TFR, AIRMET, SIGMET", 5, 1, FL_AREAS }, { "NEXRAD radar", 5, 1, FL_RADAR },
    { "Lightning", 5, 1, FL_LIGHTNING }, { "Cloud tops", 5, 1, FL_CLOUDS },
    { "Icing", 5, 1, FL_ICING }, { "Turbulence", 5, 1, FL_TURB },
    { "Ground stations", 5, 1, FL_STATIONS },
    { "Icing / turbulence level", 0, 1, 0 },
    { "", 6, 1, 0 },
};
#define NOPTS (int)(sizeof(opts) / sizeof(opts[0]))
static float op_x0, op_y0, op_x1, op_y1, op_row_h, op_col_w;
static int hover_opt = -1;
static int op_cols(void) { return 2; }
/* rows from the "FIS-B weather" heading (just before the first layer row) on show only with FIS-B */
static int opt_shown(int i) {
    static int first = -1;
    if (first < 0) { first = NOPTS; for (int k = 0; k < NOPTS; k++) if (opts[k].kind == 5) { first = k - 1; break; } }
    return fisb_on || i < first;
}
static int opt_row(int i) { int r = 0; for (int k = 0; k < i; k++) r += opts[k].col == opts[i].col && opt_shown(k); return r; }

static int opt_on(const opt_t *o) {
    switch (o->kind) {
    case 1: return (label_fields & o->val) != 0;
    case 2: return routes_on;
    case 3: return hist_minutes == (int)o->val;
    case 4: return show_labels == (int)o->val;
    case 5: return (fisb_layers & o->val) != 0;
    case 7: return dark_map;
    case 8: return lead_s == (int)o->val;
    case 9: return ring_step == (int)o->val;
    }
    return 0;
}

static void options_layout(void) {
    float u = V.dpr;
    op_row_h = 21 * u;
    op_col_w = 240 * u;
    int rows = 0;
    for (int i = 0; i < NOPTS; i++) if (opts[i].col < op_cols() && opt_shown(i)) rows = MAX(rows, opt_row(i) + 1);
    float w = op_col_w * op_cols(), h = rows * op_row_h + 16 * u;
    op_x1 = V.W - 10 * u; op_x0 = op_x1 - w;
    if (show_list > 0 && sb_x0 - 8 * u > w + 10 * u) { op_x1 = sb_x0 - 8 * u; op_x0 = op_x1 - w; }
    op_y0 = 48 * u; op_y1 = op_y0 + h;
}

static void draw_options(void) {
    if (!show_options) return;
    options_layout();
    float u = V.dpr;
    int fn = font_pick(0, 12.5f * u), fb = font_pick(1, 12.5f * u);
    panel(op_x0, op_y0, op_x1, op_y1);
    for (int i = 0; i < NOPTS; i++) {
        const opt_t *o = &opts[i];
        if (o->col >= op_cols() || !opt_shown(i)) continue;
        float x0 = op_x0 + o->col * op_col_w, y = op_y0 + 8 * u + opt_row(i) * op_row_h;
        float ty = y + op_row_h / 2 + fonts[fn].ascent / 2.0f - u;
        if (o->kind == 0) {
            draw_text(FB, V.W, V.H, fb, x0 + 12 * u, ty + 2 * u, o->name, RGB(25, 35, 70), 1);
            continue;
        }
        if (i == hover_opt) fill_rect(FB, V.W, V.H, (int)(x0 + u), (int)y, (int)(x0 + op_col_w - u), (int)(y + op_row_h), RGB(232, 238, 250), 1);
        if (o->kind == 6) {   /* level: "-  8,000 ft  +" */
            char t[32]; sb_t b; sb_init(&b, t, sizeof(t));
            sb_thou(&b, fisb_alt); sb_s(&b, " ft");
            float bx = x0 + 16 * u, tw = text_width(fb, t);
            draw_text(FB, V.W, V.H, fb, bx, ty, "<", RGB(40, 80, 170), 1);
            draw_text(FB, V.W, V.H, fn, bx + 70 * u - tw / 2, ty, t, RGB(30, 35, 55), 1);
            draw_text(FB, V.W, V.H, fb, bx + 140 * u, ty, ">", RGB(40, 80, 170), 1);
            continue;
        }
        int on = opt_on(o), radio = o->kind == 3 || o->kind == 4 || o->kind == 8 || o->kind == 9;
        float bx = x0 + 16 * u, by = y + op_row_h / 2, r = 6 * u;
        if (radio) {
            acc_disc(&ACC, bx + r, by, r, 24); acc_fill(&ACC, FB, RGB(120, 130, 160), 1);
            acc_disc(&ACC, bx + r, by, r - 1.3f * u, 24); acc_fill(&ACC, FB, RGB(255, 255, 255), 1);
            if (on) { acc_disc(&ACC, bx + r, by, r - 3.2f * u, 20); acc_fill(&ACC, FB, RGB(40, 80, 170), 1); }
        } else {
            fill_rect(FB, V.W, V.H, (int)bx, (int)(by - r), (int)(bx + 2 * r), (int)(by + r), on ? RGB(40, 80, 170) : RGB(120, 130, 160), 1);
            if (!on) fill_rect(FB, V.W, V.H, (int)(bx + 1.3f * u), (int)(by - r + 1.3f * u), (int)(bx + 2 * r - 1.3f * u), (int)(by + r - 1.3f * u), RGB(255, 255, 255), 1);
            else {
                float pts[6] = { bx + 2.8f * u, by, bx + 5.2f * u, by + 2.6f * u, bx + 9.5f * u, by - 3 * u };
                acc_stroke(&ACC, pts, 3, 0, 1.7f * u, 0);
                acc_fill(&ACC, FB, RGB(255, 255, 255), 1);
            }
        }
        draw_text(FB, V.W, V.H, fn, bx + 2 * r + 8 * u, ty, o->name, o->kind == 2 && !routes_url[0] ? RGB(150, 150, 160) : RGB(30, 35, 55), 1);
    }
}

static int options_inside(float x, float y) { return show_options && x >= op_x0 && x < op_x1 && y >= op_y0 && y < op_y1; }
static int options_row_at(float x, float y) {
    int col = (int)((x - op_x0) / op_col_w), row = (int)((y - op_y0 - 8 * V.dpr) / op_row_h);
    for (int i = 0; i < NOPTS; i++) if (opts[i].col == col && col < op_cols() && opt_shown(i) && opt_row(i) == row) return opts[i].kind ? i : -1;
    return -1;
}

static void options_click(float x, float y) {
    int i = options_row_at(x, y);
    if (i < 0) return;
    const opt_t *o = &opts[i];
    switch (o->kind) {
    case 1: label_fields ^= o->val; if (show_labels == 0) show_labels = 1; break;
    case 2: routes_on = !routes_on; break;
    case 3:
        if ((int)o->val > hist_minutes && hist_state == 3) hist_state = 0;   /* load the older part now */
        hist_minutes = (int)o->val;
        break;
    case 4: show_labels = (int)o->val; break;
    case 5: fisb_layers ^= o->val; base_dirty = 1; frames_update(); break;
    case 6: {
        float mid = op_x0 + op_col_w * o->col + 16 * V.dpr + 75 * V.dpr;
        fisb_alt = CLAMP(fisb_alt + (x < mid ? -2000 : 2000), 2000, 24000);
        if (fisb_layers & (FL_ICING | FL_TURB)) base_dirty = 1;
        break;
    }
    case 7: dark_map = !dark_map; base_dirty = 1; break;
    case 8: lead_s = (int)o->val; break;
    case 9:
        if (ring_step != (int)o->val) { ring_step = (int)o->val; if (have_rx && ring_step) rings_build(); base_dirty = 1; }
        break;
    }
    settings_save();
    overlay_dirty = 1;
}
