/* Aircraft state from data/aircraft.json, the aircraft database, icons and drawing. */

#define MAX_AC 4096
#define TRAIL 512     /* trail points kept per aircraft (thinned, see trail_keep) */
#define NONICAO 0x1000000u

enum { DB_NEW, DB_WAIT, DB_DONE };

#define HOLD_N 50
/* the rest of what readsb sends, for the info panel: NaN when not sent */
enum { X_IAS, X_TAS, X_MACH, X_WD, X_WS, X_OAT, X_TAT, X_ROLL, X_TRATE, X_MAGH, X_TRUEH, X_QNH, X_FMS, X_NAVH,
       X_VER, X_NIC, X_RC, X_NACP, X_NACV, X_SIL, X_GVA, X_SDA, X_NICB, X_GEOMRATE, X_N };
static const char *const x_keys[X_N] = { "ias", "tas", "mach", "wd", "ws", "oat", "tat", "roll", "track_rate", "mag_heading", "true_heading",
    "nav_qnh", "nav_altitude_fms", "nav_heading", "version", "nic", "rc", "nac_p", "nac_v", "sil", "gva", "sda", "nic_baro", "geom_rate" };
/* nav_modes bits */
enum { NM_AP = 1, NM_VNAV = 2, NM_ALTHOLD = 4, NM_APPROACH = 8, NM_LNAV = 16, NM_TCAS = 32 };
#define LT_N 46   /* loitering: a position a minute over the last 45 minutes */
typedef struct {
    u32 addr;
    char hex[8], flight[10], squawk[6], cat[4], src[20], emergency[16];
    char reg[16], type[8], desc[4], wtc[2], type_long[48];
    u8 has_pos, has_alt, ground, has_gs, has_track, has_rate, has_geom, mlat, tisb, stale;
    u8 db_state, db_level, shape, military;
    float shape_scale;
    double lat, lon, mx, my;      /* last reported position */
    double pos_ms;                /* client time the position was valid */
    double seen_ms;               /* client time of the last message */
    double present_ms;            /* client time it was last listed */
    float alt, alt_geom, gs, track, rate, rssi, nav_alt;
    double messages;
    /* trail ring buffer: mercator x, y and altitude (-1 ground, -2 unknown) */
    float *tx, *ty, *talt;
    u16 tn, thead;
    double tl_ms; float tl_track, tl_alt;   /* last committed trail point */
    double trail_first_unix;                /* server time of the first live trail point */
    /* history from chunks, staged until it is merged in front of the trail */
    float *hb; u16 hn, hcap;
    double hl_ms, hf_unix; float hl_track, hl_alt;
    /* last drawn screen position */
    float sx, sy, sr;
    u8 drawn;
    u8 alerted;                   /* alert shown (and notified) for this aircraft */
    u8 db_flags;                  /* aircraft database flags: 1 military, 2 interesting, 4 PIA, 8 LADD */
    /* holding: heading and position every 10 s over the last 8 minutes (hold_sample) */
    u8 hs_n, hs_head, holding;
    double hs_t[HOLD_N]; float hs_trk[HOLD_N], hs_lat[HOLD_N], hs_lon[HOLD_N];
    /* loitering (loiter_sample): minutes in one area, 0 when not */
    u8 lt_n, lt_head, loiter_min; float loiter_nm;
    double lt_last; float lt_lat[LT_N], lt_lon[LT_N]; s16 lt_alt[LT_N];
    /* the rest of what readsb sends (X_*), the autopilot modes (NM_*), and which fields came by TIS-B or MLAT */
    float xv[X_N]; u8 nav_modes; char sil_type[10], tisb_f[48], mlat_f[48];
} ac_t;

static ac_t *acs;
static int nac;
static s32 ac_hash_live[MAX_AC * 2];   /* addr -> index + 1, open addressing */
static s32 *ac_hash = ac_hash_live;    /* the replay swaps in its own (replay.h) */
static u32 selected_addr;
static int show_labels = -1;      /* -1 automatic by zoom */
static int show_all_trails;
static int hide_tisb;             /* B key / TIS-B button */
static int dark_map = 1;   /* dark by default; Options turns it off */
static int lead_s;   /* lead lines: seconds ahead along the track, 0 off */
#define INK (dark_map ? RGB(230, 233, 240) : RGB(30, 35, 55))
#define HALO (dark_map ? RGB(20, 22, 30) : RGB(255, 255, 255))
/* aircraft label fields (Options panel) */
enum { LF_CALLSIGN = 1, LF_REG = 2, LF_TYPE = 4, LF_ROUTE = 8, LF_ALT = 16, LF_SPEED = 32, LF_VS = 64, LF_HDG = 128, LF_SQUAWK = 256 };
#define LF_DEFAULT (LF_CALLSIGN | LF_TYPE | LF_ROUTE | LF_ALT | LF_SPEED)
static u32 label_fields = LF_DEFAULT;
static const char *route_of(const ac_t *a);   /* routes.h */
#define C_TISB RGB(225, 30, 125)    /* outline for TIS-B targets */
static double json_now, last_update_ms, msg_rate;
static double prev_msgs, prev_msgs_ms;
static int total_ac, pos_ac, tisb_ac;

static u32 addr_hash(u32 a) { a ^= a >> 13; a *= 0x5bd1e995u; a ^= a >> 15; return a; }

static void ac_rehash(void) {
    for (int i = 0; i < MAX_AC * 2; i++) ac_hash[i] = 0;
    for (int i = 0; i < nac; i++) {
        u32 h = addr_hash(acs[i].addr) & (MAX_AC * 2 - 1);
        while (ac_hash[h]) h = (h + 1) & (MAX_AC * 2 - 1);
        ac_hash[h] = i + 1;
    }
}

static ac_t *ac_find(u32 addr) {
    u32 h = addr_hash(addr) & (MAX_AC * 2 - 1);
    while (ac_hash[h]) {
        ac_t *a = &acs[ac_hash[h] - 1];
        if (a->addr == addr) return a;
        h = (h + 1) & (MAX_AC * 2 - 1);
    }
    return 0;
}

static ac_t *ac_get(u32 addr, const char *hex) {
    ac_t *a = ac_find(addr);
    if (a || nac >= MAX_AC) return a;
    a = &acs[nac];
    float *tx = a->tx, *ty = a->ty, *ta = a->talt;   /* trail buffers are reused per slot */
    xfree(a->hb);
    zero_bytes(a, sizeof(*a));
    a->tx = tx; a->ty = ty; a->talt = ta;
    if (!a->tx) {
        a->tx = xmalloc(TRAIL * 3 * sizeof(float));
        a->ty = a->tx + TRAIL;
        a->talt = a->ty + TRAIL;
    }
    a->addr = addr;
    scpy(a->hex, hex, sizeof(a->hex));
    a->shape = ICON_UNKNOWN;
    a->shape_scale = 1;
    nac++;
    u32 h = addr_hash(addr) & (MAX_AC * 2 - 1);
    while (ac_hash[h]) h = (h + 1) & (MAX_AC * 2 - 1);
    ac_hash[h] = nac;
    return a;
}

/* drop aircraft that have not been listed for a while (keeps slot buffers) */
static void ac_expire(double now) {
    int w = 0;
    for (int i = 0; i < nac; i++) {
        if (now - acs[i].present_ms > 30000 && acs[i].addr != selected_addr) {
            continue;
        }
        if (w != i) {
            ac_t tmp = acs[w];
            acs[w] = acs[i];
            acs[i] = tmp;
        }
        w++;
    }
    if (w != nac) { nac = w; ac_rehash(); }
}

/* ---- altitude colours (tar1090's ColorByAlt) ----------------------------- */
static const float hue_pts[][2] = {
    {0, 20}, {2000, 32.5f}, {4000, 43}, {6000, 54}, {8000, 72}, {9000, 85}, {11000, 140}, {40000, 300}, {51000, 360}};
static const float light_pts[][2] = {
    {0, 53}, {20, 50}, {32, 54}, {40, 52}, {46, 51}, {50, 46}, {60, 43}, {80, 41}, {100, 41}, {120, 41}, {140, 41},
    {160, 40}, {180, 40}, {190, 44}, {198, 50}, {200, 58}, {220, 58}, {240, 58}, {255, 55}, {266, 55}, {270, 58},
    {280, 58}, {290, 47}, {300, 43}, {310, 48}, {320, 48}, {340, 52}, {360, 53}};

static float interp(const float (*pts)[2], int n, float v) {
    float out = pts[0][1];
    for (int i = n - 1; i >= 0; i--) {
        if (v > pts[i][0]) {
            out = i == n - 1 ? pts[i][1] : pts[i][1] + (pts[i + 1][1] - pts[i][1]) * (v - pts[i][0]) / (pts[i + 1][0] - pts[i][0]);
            break;
        }
    }
    return out;
}

static u32 hsl(float h, float s, float l) {
    s = CLAMP(s, 0, 100) / 100; l = CLAMP(l, 0, 100) / 100;
    while (h < 0) h += 360;
    while (h >= 360) h -= 360;
    float c = (1 - fabs_(2 * l - 1)) * s, hp = h / 60, x = c * (1 - fabs_(hp - 2 * floor_(hp / 2) - 1)), m = l - c / 2;
    float r = 0, g = 0, b = 0;
    if (hp < 1) { r = c; g = x; } else if (hp < 2) { r = x; g = c; } else if (hp < 3) { g = c; b = x; }
    else if (hp < 4) { g = x; b = c; } else if (hp < 5) { r = x; b = c; } else { r = c; b = x; }
    return RGB((u32)((r + m) * 255 + 0.5f), (u32)((g + m) * 255 + 0.5f), (u32)((b + m) * 255 + 0.5f));
}

/* alt: feet, -1 ground, -2 unknown */
static void alt_hsl(float alt, float *h, float *s, float *l) {
    if (alt == -2) { *h = 0; *s = 0; *l = 75; return; }
    if (alt == -1) { *h = 220; *s = 0; *l = 30; return; }
    float step = alt < 8000 ? 50 : 200;
    alt = step * (float)round_(alt / step);
    *s = 88;
    *h = interp(hue_pts, sizeof(hue_pts) / sizeof(hue_pts[0]), alt);
    *l = interp(light_pts, sizeof(light_pts) / sizeof(light_pts[0]), *h);
}

static u32 alt_color(float alt) { float h, s, l; alt_hsl(alt, &h, &s, &l); return hsl(h, s, l); }

/* TIS-B target: listed as tisb_* or its position came from TIS-B (like tar1090) */
static int ac_is_tisb(const ac_t *a) {
    return a->tisb || (a->src[0] == 't' && a->src[1] == 'i' && a->src[2] == 's' && a->src[3] == 'b');
}

static float ac_alt_key(const ac_t *a) { return a->ground ? -1 : a->has_alt ? a->alt : -2; }

/* ---- filters, search and the watch list ------------------------------------ */
enum { FA_ALL, FA_LOW, FA_MID, FA_HIGH, FA_GROUND };
enum { FS_ADSB = 1, FS_MLAT = 2, FS_OTHER = 4, FS_ALL = 7 };
static int flt_alt;               /* altitude band shown (Options) */
static u32 flt_src = FS_ALL;      /* sources shown; TIS-B has its own button */
static int flt_mil;               /* military only */
static char search_q[24];         /* Find box text; filters map and list while not empty */
enum { LA_ARR = 1, LA_DEP = 2 };
static int list_ap_dir;            /* list and map: only aircraft arriving at (1), departing from (2) or both (3)... */
static char list_ap_id[8];         /* ...this airport (the Airports board's pinned one) */
static int ac_airport_dir(const ac_t *a, const char *id);   /* swim.h: LA_ARR | LA_DEP for a, at airport id */
static int search_open;
#define MAX_WATCH 24
static char watch[MAX_WATCH][12];  /* callsigns, registrations or hex codes, upper case */
static int nwatch;
enum { AL_EMERG = 1, AL_WATCH = 2, AL_NOTIFY = 4 };
static u32 alert_flags = AL_EMERG | AL_WATCH;

static int ieq(const char *a, const char *b) {
    while (*a && upper(*a) == upper(*b)) { a++; b++; }
    return !*a && !*b;
}
static int icontains(const char *h, const char *n) {
    if (!n[0]) return 1;
    for (; *h; h++) {
        u32 i = 0;
        while (n[i] && h[i] && upper(h[i]) == upper(n[i])) i++;
        if (!n[i]) return 1;
    }
    return 0;
}
static int ac_emergency(const ac_t *a) {
    return seq(a->squawk, "7700") || seq(a->squawk, "7600") || seq(a->squawk, "7500")
        || (a->emergency[0] && !seq(a->emergency, "none"));
}
static int watch_index(const ac_t *a) {
    const char *hx = a->hex[0] == '~' ? a->hex + 1 : a->hex;
    for (int i = 0; i < nwatch; i++)
        if ((a->flight[0] && ieq(watch[i], a->flight)) || (a->reg[0] && ieq(watch[i], a->reg)) || ieq(watch[i], hx)) return i;
    return -1;
}
/* 1 emergency, 2 watched, 0 neither (with the alerts switched on) */
static int ac_alert(const ac_t *a) {
    if ((alert_flags & AL_EMERG) && ac_emergency(a)) return 1;
    if ((alert_flags & AL_WATCH) && nwatch && watch_index(a) >= 0) return 2;
    return 0;
}
static void watch_add(const char *s) {
    char t[12]; u32 n = 0;
    for (; *s && n + 1 < sizeof(t); s++) {
        char c = upper(*s);
        if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-') t[n++] = c;
    }
    t[n] = 0;
    if (!n || nwatch >= MAX_WATCH) return;
    for (int i = 0; i < nwatch; i++) if (seq(watch[i], t)) return;
    scpy(watch[nwatch++], t, sizeof(watch[0]));
}
static void watch_remove(int i) {
    if (i < 0 || i >= nwatch) return;
    for (int k = i + 1; k < nwatch; k++) scpy(watch[k - 1], watch[k], sizeof(watch[0]));
    nwatch--;
}
static int ac_matches(const ac_t *a) {
    const char *q = search_q;
    return icontains(a->flight, q) || icontains(a->reg, q) || icontains(a->hex, q) || icontains(a->type, q)
        || icontains(a->squawk, q) || icontains(a->type_long, q) || icontains(route_of(a), q);
}
/* shown on the map and in the list: the selected aircraft always is */
static int ac_shown(const ac_t *a) {
    if (a->addr == selected_addr) return 1;
    if (hide_tisb && ac_is_tisb(a)) return 0;
    if (flt_mil && !a->military) return 0;
    if (flt_src != FS_ALL && !ac_is_tisb(a)) {
        u32 s = a->mlat ? FS_MLAT : a->src[0] == 'a' && a->src[1] == 'd' && a->src[2] == 's' && a->src[3] == 'b' ? FS_ADSB : FS_OTHER;
        if (!(flt_src & s)) return 0;
    }
    if (flt_alt) {
        float alt = ac_alt_key(a);
        if (flt_alt == FA_GROUND) { if (alt != -1) return 0; }
        else if (alt < 0 || (flt_alt == FA_LOW && alt >= 10000) || (flt_alt == FA_MID && (alt < 10000 || alt > 30000)) || (flt_alt == FA_HIGH && alt <= 30000)) return 0;
    }
    if (list_ap_dir && list_ap_id[0] && !(ac_airport_dir(a, list_ap_id) & list_ap_dir)) return 0;
    return !search_q[0] || ac_matches(a);
}

static u32 ac_color(const ac_t *a, int selected) {
    float h, s, l;
    float alt = ac_alt_key(a);
    if (seq(a->cat, "C3") || seq(a->type, "TWR") || (!a->type[0] && seq(a->squawk, "7777"))) alt = -1;
    alt_hsl(alt, &h, &s, &l);
    if (a->stale) { s -= 35; l += 9; }
    if (alt == -1) l += 15;
    if (selected) { s += 10; l += 5; }
    return hsl(h, s, l);
}

/* ---- icon choice (tar1090's getBaseMarker) --------------------------------- */
static const icon_map_t *icon_lookup(const icon_map_t *t, int n, const char *key) {
    int lo = 0, hi = n - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2, c = scmp(t[mid].key, key);
        if (!c) return &t[mid];
        if (c < 0) lo = mid + 1; else hi = mid - 1;
    }
    return 0;
}

static void ac_pick_shape(ac_t *a) {
    const icon_map_t *m = 0;
    a->shape = ICON_UNKNOWN; a->shape_scale = 1;
    if (a->type[0]) m = icon_lookup(icon_designators, ICON_DESIGNATORS_COUNT, a->type);
    if (!m && slen(a->desc) == 3) {
        if (seq(a->desc, "L1P") && seq(a->cat, "B4")) m = icon_lookup(icon_categories, ICON_CATEGORIES_COUNT, "B4");
        if (!m && a->wtc[0]) {
            char k[8];
            k[0] = a->desc[0]; k[1] = a->desc[1]; k[2] = a->desc[2]; k[3] = '-'; k[4] = a->wtc[0]; k[5] = 0;
            if (seq(k, "L2J-M") && seq(a->cat, "A2")) { a->shape = ICON_JET_SWEPT; return; }
            m = icon_lookup(icon_descriptions, ICON_DESCRIPTIONS_COUNT, k);
        }
        if (!m) m = icon_lookup(icon_descriptions, ICON_DESCRIPTIONS_COUNT, a->desc);
        if (!m) {
            char k[2] = { a->desc[0], 0 };
            m = icon_lookup(icon_descriptions, ICON_DESCRIPTIONS_COUNT, k);
            if (m) { a->shape = m->shape; return; }
        }
    }
    if (!m && a->cat[0]) m = icon_lookup(icon_categories, ICON_CATEGORIES_COUNT, a->cat);
    if (m) { a->shape = m->shape; a->shape_scale = m->scale; return; }
    if (a->ground && (seq(a->src, "adsb_icao_nt") || seq(a->src, "tisb_other") || seq(a->src, "tisb_trackfile")))
        a->shape = ICON_GROUND_SQUARE;
}

/* ---- aircraft database (db folder: one JSON file per hex prefix, plus icao_aircraft_types2.js) */
typedef struct {
    char key[8];
    u8 state;            /* 0 unused, 1 loading, 2 ready, 3 failed */
    char *buf; u32 len;
    u32 *tab; u32 cap;   /* (key offset, key length, value offset) triples */
} dbfile_t;

#define MAX_DBFILES 96
static dbfile_t dbfiles[MAX_DBFILES];
static dbfile_t types_db;
static char db_folder[64] = "db2";
static int types_requested;

enum { F_AIRCRAFT = 1, F_RECEIVER, F_BASEMAP, F_DB, F_TYPES, F_OSM, F_HIST, F_HIST_LIST, F_ROUTES, F_FSTATIONS, F_OUTLINE, F_AERO, F_STATS, F_OBST, F_RANGE, F_SEEN, F_COMPARE, F_RELIEF, F_FLIGHTS, F_FAA, F_LOGBOOK, F_FILED, F_SURFACE, F_TRACKS };
#define NOSTORE 0x80000000u
static void request(u32 kind, u32 idx, const char *url, int nostore) {
    js_fetch((nostore ? NOSTORE : 0) | (kind << 24) | idx, url, slen(url));
}

static u32 fnv(const char *s, u32 n) { u32 h = 2166136261u; for (u32 i = 0; i < n; i++) { h ^= (u8)s[i]; h *= 16777619u; } return h; }

/* index the members of the top-level object in place */
static int db_index(dbfile_t *f) {
    js_t j; int first = 1; u32 count = 0;
    js_init(&j, f->buf, f->len);
    if (!js_eat(&j, '{')) return 0;
    while (js_member(&j, &first, 0, 0)) { js_skip(&j); count++; }
    if (j.err) return 0;
    u32 cap = 16;
    while (cap < count * 2) cap <<= 1;
    f->tab = xcalloc(cap * 3 * sizeof(u32));
    if (!f->tab) return 0;
    f->cap = cap;
    js_init(&j, f->buf, f->len);
    js_eat(&j, '{');
    first = 1;
    while (1) {
        if (js_eat(&j, '}')) break;
        if (!first && !js_eat(&j, ',')) break;
        first = 0;
        js_peek(&j);
        const char *k = j.p + 1;
        int kl = js_str(&j, 0, 0);
        if (kl < 0 || !js_eat(&j, ':')) break;
        js_peek(&j);
        u32 v = (u32)(j.p - f->buf);
        js_skip(&j);
        u32 h = fnv(k, (u32)kl) & (cap - 1);
        while (f->tab[3 * h + 1]) h = (h + 1) & (cap - 1);
        f->tab[3 * h] = (u32)(k - f->buf); f->tab[3 * h + 1] = (u32)kl; f->tab[3 * h + 2] = v;
    }
    return 1;
}

/* value of key, as a parser positioned on it */
static int db_find(dbfile_t *f, const char *key, js_t *out) {
    if (f->state != 2 || !f->cap) return 0;
    u32 n = slen(key), h = fnv(key, n) & (f->cap - 1);
    while (f->tab[3 * h + 1]) {
        if (f->tab[3 * h + 1] == n) {
            const char *k = f->buf + f->tab[3 * h];
            u32 i = 0;
            while (i < n && k[i] == key[i]) i++;
            if (i == n) { js_init(out, f->buf + f->tab[3 * h + 2], f->len - f->tab[3 * h + 2]); return 1; }
        }
        h = (h + 1) & (f->cap - 1);
    }
    return 0;
}

static dbfile_t *db_file(const char *bkey) {
    int fresh = -1;
    for (int i = 0; i < MAX_DBFILES; i++) {
        if (dbfiles[i].state && seq(dbfiles[i].key, bkey)) return &dbfiles[i];
        if (!dbfiles[i].state && fresh < 0) fresh = i;
    }
    if (fresh < 0) return 0;
    dbfile_t *f = &dbfiles[fresh];
    scpy(f->key, bkey, sizeof(f->key));
    f->state = 1;
    char url[128]; sb_t b; sb_init(&b, url, sizeof(url));
    sb_s(&b, db_folder); sb_c(&b, '/'); sb_s(&b, bkey); sb_s(&b, ".js");
    request(F_DB, (u32)fresh, url, 0);
    return f;
}

static void db_apply_type(ac_t *a) {
    js_t j;
    if (!a->type[0] || !db_find(&types_db, a->type, &j)) return;
    int first = 1;
    char tl[48] = "", desc[8] = "", wtc[4] = "";
    if (!js_eat(&j, '[')) return;
    if (js_elem(&j, &first)) js_str_or_null(&j, tl, sizeof(tl));
    if (js_elem(&j, &first)) js_str_or_null(&j, desc, sizeof(desc));
    if (js_elem(&j, &first)) js_str_or_null(&j, wtc, sizeof(wtc));
    if (!a->type_long[0]) scpy(a->type_long, tl, sizeof(a->type_long));
    scpy(a->desc, desc, sizeof(a->desc));
    scpy(a->wtc, wtc, sizeof(a->wtc));
}

/* walk the db tree for one aircraft; returns when it must wait for a file */
static void db_resolve(ac_t *a) {
    if (a->db_state == DB_DONE) return;
    if (a->addr & NONICAO) { a->db_state = DB_DONE; return; }
    char hex[8];
    for (int i = 0; i < 6; i++) hex[i] = upper(a->hex[i]);
    hex[6] = 0;
    if (!a->db_level) a->db_level = 1;
    while (a->db_level <= 5) {
        char bkey[8];
        for (int i = 0; i < a->db_level; i++) bkey[i] = hex[i];
        bkey[a->db_level] = 0;
        dbfile_t *f = db_file(bkey);
        if (!f || f->state == 3) break;
        if (f->state == 1) { a->db_state = DB_WAIT; return; }
        js_t j;
        if (db_find(f, hex + a->db_level, &j)) {
            int first = 1;
            char flags[8] = "";
            if (js_eat(&j, '[')) {
                if (js_elem(&j, &first)) js_str_or_null(&j, a->reg, sizeof(a->reg));
                if (js_elem(&j, &first)) js_str_or_null(&j, a->type, sizeof(a->type));
                if (js_elem(&j, &first)) js_str_or_null(&j, flags, sizeof(flags));
                if (js_elem(&j, &first)) js_str_or_null(&j, a->type_long, sizeof(a->type_long));
            }
            a->military = flags[0] == '1';
            a->db_flags = (u8)((flags[0] == '1') | (flags[0] && flags[1] == '1') << 1 | (flags[0] && flags[1] && flags[2] == '1') << 2 | (flags[0] && flags[1] && flags[2] && flags[3] == '1') << 3);
            break;
        }
        /* descend if the next level exists */
        int deeper = 0;
        if (db_find(f, "children", &j) && js_eat(&j, '[')) {
            char want[8], c[8];
            for (int i = 0; i <= a->db_level; i++) want[i] = hex[i];
            want[a->db_level + 1] = 0;
            int first = 1;
            while (js_elem(&j, &first)) {
                if (js_str(&j, c, sizeof(c)) < 0) break;
                if (seq(c, want)) { deeper = 1; break; }
            }
        }
        if (!deeper) break;
        a->db_level++;
    }
    a->db_state = DB_DONE;
    db_apply_type(a);
    ac_pick_shape(a);
}

static void db_loaded(u32 idx, char *buf, u32 len, int ok) {
    dbfile_t *f = idx == 0xffffff ? &types_db : idx < MAX_DBFILES ? &dbfiles[idx] : 0;
    if (!f) { xfree(buf); return; }
    f->buf = buf; f->len = len;
    f->state = ok && buf && db_index(f) ? 2 : 3;
    if (f->state == 3) { xfree(buf); f->buf = 0; }
    for (int i = 0; i < nac; i++) {
        if (f == &types_db) { db_apply_type(&acs[i]); ac_pick_shape(&acs[i]); }
        else if (acs[i].db_state == DB_WAIT) acs[i].db_state = DB_NEW;
    }
}

/* ---- aircraft.json ------------------------------------------------------- */
static u32 parse_hex(const char *s, int *nonicao) {
    u32 v = 0;
    *nonicao = 0;
    if (*s == '~') { *nonicao = 1; s++; }
    for (int i = 0; i < 6 && s[i]; i++) {
        char c = s[i];
        v = v * 16 + (u32)(c >= 'a' ? c - 'a' + 10 : c >= 'A' ? c - 'A' + 10 : c - '0');
    }
    return v;
}

/* Trails keep a point when the aircraft turns (4 degrees), climbs or descends
 * (250 ft) or every 20 s; the drawn trail always ends at the live position. */
static int trail_keep(double dt_ms, float track, float last_track, float alt, float last_alt) {
    if (dt_ms >= 20000) return 1;
    if (track >= 0 && last_track >= 0) {
        float d = track - last_track;
        if (d > 180) d -= 360;
        if (d < -180) d += 360;
        if (d >= 4 || d <= -4) return 1;
    }
    float da = alt - last_alt;
    return da >= 250 || da <= -250 || ((alt < 0) != (last_alt < 0));
}

static void trail_push(ac_t *a, double mx, double my, float alt, float track, double t_ms) {
    if (a->tn && !trail_keep(t_ms - a->tl_ms, track, a->tl_track, alt, a->tl_alt)) return;
    a->tx[a->thead] = (float)mx; a->ty[a->thead] = (float)my; a->talt[a->thead] = alt;
    a->thead = (u16)((a->thead + 1) % TRAIL);
    if (a->tn < TRAIL) a->tn++;
    a->tl_ms = t_ms; a->tl_track = track; a->tl_alt = alt;
}

/* Holding (or circling): in the last 8 minutes it turned the same way through
 * at least 340 degrees, over at least 3 minutes, inside 15 nm, 2,000 ft or
 * higher and not a helicopter. A racetrack hold turns 360 degrees every 4 to
 * 6 minutes; vectors onto an approach turn less, and S-turns cancel out. */
static void hold_sample(ac_t *a, double t_ms) {
    if (!a->has_track || a->ground || a->desc[0] == 'H' || !a->has_alt || a->alt < 2000) { a->hs_n = 0; a->holding = 0; return; }
    if (a->hs_n) {
        double last = a->hs_t[(a->hs_head + HOLD_N - 1) % HOLD_N];
        if (t_ms - last < 10000) return;
        if (t_ms - last > 40000) a->hs_n = 0;   /* a gap: start again */
    }
    int h = a->hs_head;
    a->hs_t[h] = t_ms; a->hs_trk[h] = a->track; a->hs_lat[h] = (float)a->lat; a->hs_lon[h] = (float)a->lon;
    a->hs_head = (u8)((h + 1) % HOLD_N);
    if (a->hs_n < HOLD_N) a->hs_n++;
    float turn = 0, la0 = 90, la1 = -90, lo0 = 180, lo1 = -180;
    double t0 = t_ms;
    for (int i = a->hs_n - 1; i >= 0; i--) {
        int k = (a->hs_head + HOLD_N - 1 - i) % HOLD_N;   /* oldest first */
        if (a->hs_t[k] < t_ms - 480000) continue;
        if (a->hs_t[k] < t0) t0 = a->hs_t[k];
        la0 = MIN(la0, a->hs_lat[k]); la1 = MAX(la1, a->hs_lat[k]); lo0 = MIN(lo0, a->hs_lon[k]); lo1 = MAX(lo1, a->hs_lon[k]);
        if (i < a->hs_n - 1) {
            int kp = (k + HOLD_N - 1) % HOLD_N;
            if (a->hs_t[kp] < t_ms - 480000) continue;
            float d = a->hs_trk[k] - a->hs_trk[kp];
            if (d > 180) d -= 360;
            if (d < -180) d += 360;
            turn += d;
        }
    }
    float size = (float)gc_dist_nm(la0, lo0, la1, lo1);
    a->holding = t_ms - t0 >= 180000 && (turn >= 340 || turn <= -340) && size <= 15;
}

/* Loitering (survey, photo, patrol flights): for 30 minutes or more it stayed
 * within 10 nm of one point, flew at least 30 nm doing it, kept within 1,500 ft
 * of one altitude (flight training throws its altitude about), and the middle
 * of the area is not within 3 nm of a runway of 2,000 ft or more (pattern work). Holding is
 * shown as such instead. */
static int long_runway_within(double lat, double lon, double nm, int ft);   /* emergency.h */
static int loiter_check(const ac_t *a, int m, float *radius) {
    float clat = 0, clon = 0; int amin = 99999, amax = -99999;
    for (int i = 0; i < m; i++) {
        int k = (a->lt_head + LT_N - 1 - i) % LT_N;
        clat += a->lt_lat[k]; clon += a->lt_lon[k];
        amin = MIN(amin, a->lt_alt[k] * 2); amax = MAX(amax, a->lt_alt[k] * 2);
    }
    clat /= m; clon /= m;
    if (amax - amin > 1500) return 0;
    float rmax = 0, path = 0;
    for (int i = 0; i < m; i++) {
        int k = (a->lt_head + LT_N - 1 - i) % LT_N;
        rmax = MAX(rmax, (float)gc_dist_nm(clat, clon, a->lt_lat[k], a->lt_lon[k]));
        if (rmax > 10) return 0;
        if (i) { int kp = (k + 1) % LT_N; path += (float)gc_dist_nm(a->lt_lat[kp], a->lt_lon[kp], a->lt_lat[k], a->lt_lon[k]); }
    }
    if (path < 30 * (m - 1) / 30.0f) return 0;
    if (long_runway_within(clat, clon, 3, 2000)) return 0;   /* not heliports: patrols fly over cities */
    *radius = rmax;
    return 1;
}
static void loiter_sample(ac_t *a, double t_ms) {
    if (!a->has_pos || a->ground || !a->has_alt) { a->lt_n = 0; a->loiter_min = 0; return; }
    if (a->lt_n && t_ms - a->lt_last < 60000) return;
    if (a->lt_n && t_ms - a->lt_last > 180000) a->lt_n = 0;   /* a gap: start again */
    int h = a->lt_head;
    a->lt_lat[h] = (float)a->lat; a->lt_lon[h] = (float)a->lon; a->lt_alt[h] = (s16)CLAMP(a->alt / 2, -16000, 32000);
    a->lt_head = (u8)((h + 1) % LT_N); a->lt_last = t_ms;
    if (a->lt_n < LT_N) a->lt_n++;
    a->loiter_min = 0;
    float r;
    for (int m = a->lt_n; m >= 31; m -= 5)   /* the longest stretch, in 5-minute steps */
        if (loiter_check(a, m, &r)) { a->loiter_min = (u8)(m - 1); a->loiter_nm = r; break; }
}

static void parse_aircraft_obj(js_t *j, double recv_ms) {
    char key[24], hex[12] = "";
    char flight[10] = "", squawk[6] = "", cat[4] = "", src[20] = "", emerg[16] = "";
    double lat = 0, lon = 0, alt = 0, alt_geom = 0, gs = 0, track = 0, heading = 0, rate = 0, rssi = 0, seen = 0, seen_pos = 0, msgs = 0, nav_alt = 0;
    int has_lat = 0, has_lon = 0, has_alt = 0, ground = 0, has_geom = 0, has_gs = 0, has_track = 0, has_heading = 0, has_rate = 0, has_seen_pos = 0, has_nav = 0;
    int mlat = 0, tisb = 0;
    float xv[X_N]; for (int i = 0; i < X_N; i++) xv[i] = NAN_F;
    int nav_modes = 0; char sil_type[10] = "", tisb_f[48] = "", mlat_f[48] = "";
    int first = 1;
    while (js_member(j, &first, key, sizeof(key))) {
        int c = js_peek(j);
        if (seq(key, "hex")) js_str_or_null(j, hex, sizeof(hex));
        else if (seq(key, "flight")) js_str_or_null(j, flight, sizeof(flight));
        else if (seq(key, "squawk")) js_str_or_null(j, squawk, sizeof(squawk));
        else if (seq(key, "category")) js_str_or_null(j, cat, sizeof(cat));
        else if (seq(key, "type")) js_str_or_null(j, src, sizeof(src));
        else if (seq(key, "emergency")) js_str_or_null(j, emerg, sizeof(emerg));
        else if (seq(key, "alt_baro")) {
            if (c == '"') { char g[12]; js_str(j, g, sizeof(g)); ground = seq(g, "ground"); has_alt = ground; }
            else { alt = js_num(j); has_alt = 1; }
        }
        else if (seq(key, "lat") && c != 'n') { lat = js_num(j); has_lat = 1; }
        else if (seq(key, "lon") && c != 'n') { lon = js_num(j); has_lon = 1; }
        else if (seq(key, "alt_geom") && c != 'n') { alt_geom = js_num(j); has_geom = 1; }
        else if (seq(key, "gs") && c != 'n') { gs = js_num(j); has_gs = 1; }
        else if (seq(key, "track") && c != 'n') { track = js_num(j); has_track = 1; }
        else if ((seq(key, "true_heading") || seq(key, "mag_heading")) && c != 'n') {
            double h = js_num(j);
            xv[key[0] == 't' ? X_TRUEH : X_MAGH] = (float)h;
            if (key[0] == 't' || !has_heading) { heading = h; has_heading = 1; }
        }
        else if (seq(key, "baro_rate") && c != 'n') { rate = js_num(j); has_rate = 1; }
        else if (seq(key, "geom_rate") && c != 'n') { double g = js_num(j); xv[X_GEOMRATE] = (float)g; if (!has_rate) { rate = g; has_rate = 1; } }
        else if (seq(key, "rssi") && c != 'n') rssi = js_num(j);
        else if (seq(key, "seen") && c != 'n') seen = js_num(j);
        else if (seq(key, "seen_pos") && c != 'n') { seen_pos = js_num(j); has_seen_pos = 1; }
        else if (seq(key, "messages") && c != 'n') msgs = js_num(j);
        else if (seq(key, "nav_altitude_mcp") && c != 'n') { nav_alt = js_num(j); has_nav = 1; }
        else if (seq(key, "nav_modes") && c == '[') {
            int f2 = 1; char m[12];
            j->p++;
            while (js_elem(j, &f2)) {
                if (js_str(j, m, sizeof(m)) < 0) break;
                nav_modes |= seq(m, "autopilot") ? NM_AP : seq(m, "vnav") ? NM_VNAV : seq(m, "althold") ? NM_ALTHOLD
                           : seq(m, "approach") ? NM_APPROACH : seq(m, "lnav") ? NM_LNAV : seq(m, "tcas") ? NM_TCAS : 0;
            }
        }
        else if (seq(key, "sil_type")) js_str_or_null(j, sil_type, sizeof(sil_type));
        else if ((seq(key, "mlat") || seq(key, "tisb")) && c == '[') {
            int is_mlat = key[0] == 'm', f2 = 1;
            char fld[12];
            j->p++;
            sb_t fl; sb_init(&fl, is_mlat ? mlat_f : tisb_f, sizeof(tisb_f));
            while (js_elem(j, &f2)) {
                if (js_str(j, fld, sizeof(fld)) < 0) break;
                if (seq(fld, "lat")) { if (is_mlat) mlat = 1; else tisb = 1; }
                if (seq(fld, "lon")) continue;   /* "position" stands for lat and lon */
                if (fl.n) sb_c(&fl, ' ');
                sb_s(&fl, seq(fld, "lat") ? "position" : fld);
            }
        }
        else if (c != 'n' && c != '"' && c != '[' && c != '{') {
            int k = 0;
            while (k < X_N && !seq(key, x_keys[k])) k++;
            if (k < X_N) xv[k] = (float)js_num(j); else js_skip(j);
        }
        else js_skip(j);
    }
    if (!hex[0]) return;
    int non;
    u32 addr = parse_hex(hex, &non) | (non ? NONICAO : 0);
    ac_t *a = ac_get(addr, hex);
    if (!a) return;
    trim_right(flight);
    scpy(a->flight, flight, sizeof(a->flight));
    scpy(a->squawk, squawk, sizeof(a->squawk));
    scpy(a->emergency, emerg, sizeof(a->emergency));
    scpy(a->src, src, sizeof(a->src));
    if (!seq(a->cat, cat)) { scpy(a->cat, cat, sizeof(a->cat)); if (a->db_state == DB_DONE) ac_pick_shape(a); }
    a->has_alt = (u8)has_alt; a->ground = (u8)ground; a->alt = (float)alt;
    a->has_geom = (u8)has_geom; a->alt_geom = (float)alt_geom;
    a->has_gs = (u8)has_gs; a->gs = (float)gs;
    a->has_track = (u8)(has_track || has_heading); a->track = (float)(has_track ? track : heading);
    a->has_rate = (u8)has_rate; a->rate = (float)rate;
    a->nav_alt = has_nav ? (float)nav_alt : -1;
    a->rssi = (float)rssi; a->messages = msgs;
    a->mlat = (u8)mlat; a->tisb = (u8)tisb;
    for (int i = 0; i < X_N; i++) a->xv[i] = xv[i];
    a->nav_modes = (u8)nav_modes; scpy(a->sil_type, sil_type, sizeof(a->sil_type));
    scpy(a->tisb_f, tisb_f, sizeof(a->tisb_f)); scpy(a->mlat_f, mlat_f, sizeof(a->mlat_f));
    a->seen_ms = recv_ms - seen * 1000;
    a->present_ms = recv_ms;
    if (has_lat && has_lon && has_seen_pos) {
        double pms = recv_ms - seen_pos * 1000;
        if (!a->has_pos || lat != a->lat || lon != a->lon) {
            a->lat = lat; a->lon = lon;
            a->mx = merc_x(lon); a->my = merc_y(lat);
            a->pos_ms = pms;
            if (!a->tn && json_now > 0) a->trail_first_unix = json_now - seen_pos;
            trail_push(a, a->mx, a->my, ac_alt_key(a), a->has_track ? a->track : -1, pms);
        }
        a->has_pos = 1;
        hold_sample(a, pms);
        loiter_sample(a, pms);
    }
    if (a->db_state == DB_NEW && a->addr == 0) a->db_state = DB_DONE;
}

static void aircraft_update(const char *buf, u32 len, double recv_ms) {
    js_t j; char key[16]; int first = 1;
    js_init(&j, buf, len);
    if (!js_eat(&j, '{')) return;
    while (js_member(&j, &first, key, sizeof(key))) {
        if (seq(key, "now")) json_now = js_num(&j);
        else if (seq(key, "messages")) {
            double m = js_num(&j);
            if (prev_msgs_ms > 0 && recv_ms > prev_msgs_ms && m >= prev_msgs) {
                double r = (m - prev_msgs) / ((recv_ms - prev_msgs_ms) / 1000);
                msg_rate = msg_rate > 0 ? msg_rate * 0.6 + r * 0.4 : r;
            }
            prev_msgs = m; prev_msgs_ms = recv_ms;
        }
        else if (seq(key, "aircraft") && js_peek(&j) == '[') {
            int f2 = 1;
            j.p++;
            while (js_elem(&j, &f2)) {
                if (js_peek(&j) != '{') { js_skip(&j); continue; }
                j.p++;
                parse_aircraft_obj(&j, recv_ms);
            }
        }
        else js_skip(&j);
    }
    ac_expire(recv_ms);
    total_ac = 0; pos_ac = 0; tisb_ac = 0;
    for (int i = 0; i < nac; i++) {
        ac_t *a = &acs[i];
        if (recv_ms - a->present_ms > 5000) continue;
        total_ac++;
        a->stale = (u8)(a->has_pos && recv_ms - a->pos_ms > 15000);
        if (a->has_pos && recv_ms - a->pos_ms < 60000) { pos_ac++; if (ac_is_tisb(a)) tisb_ac++; }
    }
    last_update_ms = recv_ms;
}

/* a few database walks per frame so a full update never stalls */
static void db_pump(void) {
    int budget = 64;
    if (!types_requested) {
        types_requested = 1;
        types_db.state = 1;
        char url[128]; sb_t b; sb_init(&b, url, sizeof(url));
        sb_s(&b, db_folder); sb_s(&b, "/icao_aircraft_types2.js");
        request(F_TYPES, 0xffffff, url, 0);
    }
    for (int i = 0; i < nac && budget; i++) {
        if (acs[i].db_state == DB_NEW) { db_resolve(&acs[i]); budget--; }
    }
}

/* ---- drawing ------------------------------------------------------------- */

/* displayed position: dead reckoning along the track for up to 3 s */
static void ac_now_pos(const ac_t *a, double now, double *mx, double *my) {
    *mx = a->mx; *my = a->my;
    if (!a->has_gs || !a->has_track || a->ground || a->gs < 1) return;
    double dt = (now - a->pos_ms) / 1000;
    if (dt <= 0) return;
    if (dt > 3) dt = 3;
    double nm = a->gs * dt / 3600, s, c;
    sincos_(a->track * PI / 180, &s, &c);
    double lat = a->lat + nm * c / 60;
    double lon = a->lon + nm * s / (60 * MAX(0.01, cos_(a->lat * PI / 180)));
    *mx = merc_x(lon); *my = merc_y(lat);
}

static float icon_scale(const ac_t *a) {
    return V.dpr * a->shape_scale * (V.z >= 8.5 ? 1.0f : 0.9f);
}

static void draw_icon(ac_t *a, float x, float y, u32 fill, u32 outline, float stroke_mult) {
    const icon_shape_t *s = &icon_shapes[a->shape];
    float k = icon_scale(a) / ICON_UNIT;
    double sn = 0, cs = 1;
    if (!s->no_rotate && a->has_track) sincos_(a->track * PI / 180, &sn, &cs);
    float ca = (float)cs, sa = (float)sn;
    float stroke = 2 * 0.9f * s->stroke_px * icon_scale(a) * stroke_mult;
    static float buf[2 * 2048];
    for (int pass = 0; pass < 3; pass++) {
        int r0 = pass == 2 ? s->accent0 : s->fill0, nr = pass == 2 ? s->naccent : s->nfill;
        for (int r = r0; r < r0 + nr; r++) {
            u32 st = icon_rings[3 * r], n = icon_rings[3 * r + 1], closed = icon_rings[3 * r + 2];
            if (n > 2048) n = 2048;
            for (u32 i = 0; i < n; i++) {
                float px = icon_pts[2 * (st + i)] * k, py = icon_pts[2 * (st + i) + 1] * k;
                buf[2 * i] = x + px * ca - py * sa;
                buf[2 * i + 1] = y + px * sa + py * ca;
            }
            if (pass == 0) acc_stroke(&ACC, buf, (int)n, 1, stroke, 1);
            else if (pass == 1) acc_poly(&ACC, buf, (int)n);
            else acc_stroke(&ACC, buf, (int)n, (int)closed, MAX(0.7f * V.dpr, 0.9f * s->accent_px * icon_scale(a)), 0);
        }
        acc_fill(&ACC, FB, pass == 1 ? fill : outline, 1);
    }
    a->sx = x; a->sy = y;
    a->sr = MAX(s->w, s->h) * 0.5f * icon_scale(a);
    a->drawn = 1;
}

static void draw_trail(const ac_t *a, double now) {
    if (a->tn < 1) return;
    float w = 1.6f * V.dpr;
    u32 cur = 0;
    int have = 0;
    float px = 0, py = 0;
    for (int i = 0; i < a->tn; i++) {
        int idx = (a->thead + TRAIL - a->tn + i) % TRAIL;
        float x = (float)((a->tx[idx] - V.vx0) * V.scale), y = (float)((a->ty[idx] - V.vy0) * V.scale);
        if (i) {
            u32 c = alt_color(a->talt[idx]);
            if (have && c != cur) acc_fill(&ACC, FB, cur, 0.9f);
            cur = c; have = 1;
            acc_segment(&ACC, px, py, x, y, w / 2);
            acc_disc(&ACC, x, y, w / 2, 6);
        }
        px = x; py = y;
    }
    /* last kept point to where the aircraft is now */
    double mx, my;
    ac_now_pos(a, now, &mx, &my);
    float x = (float)((mx - V.vx0) * V.scale), y = (float)((my - V.vy0) * V.scale);
    u32 c = alt_color(ac_alt_key(a));
    if (have && c != cur) { acc_fill(&ACC, FB, cur, 0.9f); have = 0; }
    acc_segment(&ACC, px, py, x, y, w / 2);
    acc_fill(&ACC, FB, c, 0.9f);
    (void)have;
}

static void fmt_alt(sb_t *b, const ac_t *a) {
    if (a->ground) sb_s(b, "ground");
    else if (a->has_alt) fmt_altv(b, a->alt);
    else sb_s(b, "?");
}

static int labels_on(void) { return show_labels < 0 ? V.z >= 8.5 : show_labels; }

/* dotted line to where the aircraft will be in lead_s seconds at its ground speed and track */
static void draw_lead(const ac_t *a, double now) {
    if (!a->has_gs || !a->has_track || a->ground || a->gs < 30 || now - a->pos_ms > 15000) return;
    double mx, my;
    ac_now_pos(a, now, &mx, &my);
    double nm = a->gs * lead_s / 3600, s, c, lat = merc_lat(my), lon = merc_lon(mx);
    sincos_(a->track * PI / 180, &s, &c);
    double lat2 = lat + nm * c / 60, lon2 = lon + nm * s / (60 * MAX(0.01, cos_(lat * PI / 180)));
    float x0 = (float)((mx - V.vx0) * V.scale), y0 = (float)((my - V.vy0) * V.scale);
    float x1 = (float)((merc_x(lon2) - V.vx0) * V.scale), y1 = (float)((merc_y(lat2) - V.vy0) * V.scale);
    float dx = x1 - x0, dy = y1 - y0, len = (float)sqrt_(dx * dx + dy * dy), u = V.dpr;
    if (len < 8 * u) return;
    if ((x0 < 0 && x1 < 0) || (y0 < 0 && y1 < 0) || (x0 > V.W && x1 > V.W) || (y0 > V.H && y1 > V.H)) return;
    u32 col = ac_color(a, a->addr == selected_addr);
    float gap = 6 * u;
    int dots = (int)(len / gap);
    if (dots > 4000) dots = 4000;
    for (int k = 2; k <= dots; k++) {   /* start clear of the icon */
        float t = k * gap / len, x = x0 + dx * t, y = y0 + dy * t;
        if (x < -4 || y < -4 || x > V.W + 4 || y > V.H + 4) continue;
        acc_disc(&ACC, x, y, 1.9f * u, 8); acc_fill(&ACC, FB, dark_map ? RGB(10, 10, 16) : RGB(40, 40, 50), 0.8f);
        acc_disc(&ACC, x, y, 1.25f * u, 8); acc_fill(&ACC, FB, col, 1);
    }
    acc_disc(&ACC, x1, y1, 3.2f * u, 12); acc_fill(&ACC, FB, dark_map ? RGB(10, 10, 16) : RGB(40, 40, 50), 0.85f);
    acc_disc(&ACC, x1, y1, 2.3f * u, 12); acc_fill(&ACC, FB, col, 1);
}

/* Zoomed out (below zoom 6.5) with grouping on, aircraft whose icons would
 * crowd within about 30 px are drawn as one disc with their count; a click on
 * it zooms in there. The selected aircraft and alerting ones always show. */
static int cluster_on = 0, n_clusters;   /* off unless chosen in Options */
typedef struct { float x, y, sx, sy; int n; float alt; } clus_t;
#define MAX_CLUS 512
static clus_t clus[MAX_CLUS];
static void interest_mark(const ac_t *a, float x, float y);   /* insights.h */
static int clusters_active(void) { return cluster_on && V.z < 6.5; }

static void draw_clusters(void) {
    float u = V.dpr;
    int f = font_pick(1, 11.5f * u);
    for (int c = 0; c < n_clusters; c++) {
        clus_t *k = &clus[c];
        if (k->n < 3) continue;
        float r = (9 + 2.2f * (float)log_(k->n) / 0.693f) * u;
        acc_disc(&ACC, k->x, k->y, r + 1.6f * u, 32); acc_fill(&ACC, FB, dark_map ? RGB(15, 15, 20) : RGB(255, 255, 255), 0.95f);
        acc_disc(&ACC, k->x, k->y, r, 32); acc_fill(&ACC, FB, alt_color(k->alt), 0.92f);
        char t[8]; sb_t b; sb_init(&b, t, sizeof(t)); sb_i(&b, k->n);
        float tw = text_width(f, t);
        draw_text(FB, V.W, V.H, f, k->x - tw / 2, k->y + fonts[f].ascent / 2.0f - u, t, RGB(15, 15, 25), 1);
    }
}
/* a group under (x, y), as its index + 1 */
static int cluster_hit(float x, float y) {
    if (!clusters_active()) return 0;
    for (int c = 0; c < n_clusters; c++) {
        clus_t *k = &clus[c];
        if (k->n < 3) continue;
        float r = (12 + 2.2f * (float)log_(k->n) / 0.693f) * V.dpr, dx = x - k->x, dy = y - k->y;
        if (dx * dx + dy * dy < r * r) return c + 1;
    }
    return 0;
}

static void draw_aircraft(double now) {
    static u16 order[MAX_AC];
    static s16 cl_of[MAX_AC];   /* per order index: its group, -1 none */
    static float lab_box[512][4];
    int nlab = 0;
    int n = 0;
    for (int i = 0; i < nac; i++) {
        acs[i].drawn = 0;
        if (acs[i].has_pos && now - acs[i].pos_ms < 60000 && now - acs[i].present_ms < 30000
            && ac_shown(&acs[i])) order[n++] = (u16)i;
    }
    /* insertion sort by altitude so higher aircraft draw on top */
    for (int i = 1; i < n; i++) {
        u16 v = order[i];
        float key = ac_alt_key(&acs[v]);
        int k = i - 1;
        while (k >= 0 && ac_alt_key(&acs[order[k]]) > key) { order[k + 1] = order[k]; k--; }
        order[k + 1] = v;
    }
    for (int i = 0; i < nac; i++)
        if ((show_all_trails || acs[i].addr == selected_addr) && acs[i].has_pos
            && now - acs[i].pos_ms < 60000 && ac_shown(&acs[i]))
            draw_trail(&acs[i], now);
    if (lead_s) for (int oi = 0; oi < n; oi++) draw_lead(&acs[order[oi]], now);
    n_clusters = 0;
    for (int oi = 0; oi < n; oi++) cl_of[oi] = -1;
    if (clusters_active()) {
        float R = 30 * V.dpr;
        for (int oi = n - 1; oi >= 0; oi--) {   /* highest first: they seed the groups */
            ac_t *a = &acs[order[oi]];
            if (a->addr == selected_addr || ac_alert(a)) continue;
            double mx, my;
            ac_now_pos(a, now, &mx, &my);
            float x = (float)((mx - V.vx0) * V.scale), y = (float)((my - V.vy0) * V.scale);
            if (x < -60 || y < -60 || x > V.W + 60 || y > V.H + 60) continue;
            int c = 0;
            while (c < n_clusters && ((clus[c].sx - x) * (clus[c].sx - x) + (clus[c].sy - y) * (clus[c].sy - y) > R * R)) c++;
            if (c == n_clusters) {
                if (n_clusters == MAX_CLUS) continue;
                clus[c].sx = x; clus[c].sy = y; clus[c].x = clus[c].y = 0; clus[c].n = 0; clus[c].alt = 0; n_clusters++;
            }
            clus[c].x += x; clus[c].y += y; clus[c].n++; clus[c].alt += MAX(ac_alt_key(a), 0);
            cl_of[oi] = (s16)c;
        }
        for (int c = 0; c < n_clusters; c++) { clus[c].x /= clus[c].n; clus[c].y /= clus[c].n; clus[c].alt /= clus[c].n; }
    }
    int lab = labels_on();
    int lf = font_pick(0, 11 * V.dpr), lfb = font_pick(1, 11.5f * V.dpr);
    for (int oi = 0; oi < n; oi++) {
        ac_t *a = &acs[order[oi]];
        double mx, my;
        ac_now_pos(a, now, &mx, &my);
        float x = (float)((mx - V.vx0) * V.scale), y = (float)((my - V.vy0) * V.scale);
        if (x < -60 || y < -60 || x > V.W + 60 || y > V.H + 60) continue;
        if (cl_of[oi] >= 0 && clus[cl_of[oi]].n >= 3) continue;   /* drawn as its group */
        int sel = a->addr == selected_addr;
        a->stale = (u8)(now - a->pos_ms > 15000);
        if (sel) {
            float r = MAX(icon_shapes[a->shape].w, icon_shapes[a->shape].h) * 0.5f * icon_scale(a) + 5 * V.dpr;
            acc_disc(&ACC, x, y, r, 32);
            acc_fill(&ACC, FB, RGB(255, 255, 255), 0.55f);
            float pts[2 * 48];
            for (int k = 0; k < 48; k++) { double s, c; sincos_(2 * PI * k / 48, &s, &c); pts[2 * k] = x + r * (float)c; pts[2 * k + 1] = y + r * (float)s; }
            acc_stroke(&ACC, pts, 48, 1, 1.6f * V.dpr, 0);
            acc_fill(&ACC, FB, RGB(20, 60, 160), 1);
        }
        int tisb = ac_is_tisb(a), al = ac_alert(a);
        if (al) {   /* pulsing ring: red for an emergency, orange for the watch list */
            double ph = now / 600.0; ph -= floor_(ph);
            float r = MAX(icon_shapes[a->shape].w, icon_shapes[a->shape].h) * 0.5f * icon_scale(a) + (8 + 8 * (float)ph) * V.dpr;
            float pts[2 * 48];
            for (int k = 0; k < 48; k++) { double s, c; sincos_(2 * PI * k / 48, &s, &c); pts[2 * k] = x + r * (float)c; pts[2 * k + 1] = y + r * (float)s; }
            acc_stroke(&ACC, pts, 48, 1, 2.4f * V.dpr, 0);
            acc_fill(&ACC, FB, al == 1 ? RGB(235, 20, 20) : RGB(255, 150, 0), 0.95f - 0.6f * (float)ph);
        }
        u32 outline = ac_emergency(a) ? RGB(230, 0, 0)
            : tisb ? C_TISB : RGB(0, 0, 0);
        draw_icon(a, x, y, ac_color(a, sel), outline, tisb ? 1.8f : 1.0f);
        interest_mark(a, x, y);
        if (lab || sel) {
            char l1[48], l2[64], l3[48]; sb_t b;
            u32 lfm = label_fields;
            /* line 1: identity */
            sb_init(&b, l1, sizeof(l1));
            if (lfm & LF_CALLSIGN) sb_s(&b, a->flight[0] ? a->flight : (lfm & LF_REG) && a->reg[0] ? "" : a->reg[0] ? a->reg : a->hex);
            if ((lfm & LF_REG) && a->reg[0] && !seq(a->reg, a->flight)) { if (b.n) sb_s(&b, "  "); sb_s(&b, a->reg); }
            if ((lfm & LF_TYPE) && a->type[0]) { if (b.n) sb_s(&b, "  "); sb_s(&b, a->type); }
            /* line 2: flight data */
            sb_init(&b, l2, sizeof(l2));
            if (lfm & LF_ALT) fmt_alt(&b, a);
            if ((lfm & LF_SPEED) && a->has_gs && !a->ground) { if (b.n) sb_s(&b, "  "); fmt_spd(&b, a->gs); sb_c(&b, ' '); sb_s(&b, spd_unit()); }
            if ((lfm & LF_VS) && a->has_rate && !a->ground && (a->rate >= 100 || a->rate <= -100)) {
                if (b.n) sb_s(&b, "  ");
                fmt_vs(&b, a->rate, 1);
            }
            if ((lfm & LF_HDG) && a->has_track) { if (b.n) sb_s(&b, "  "); sb_i(&b, (s64)(a->track + 0.5f)); sb_c(&b, (char)0xb0); }
            if ((lfm & LF_SQUAWK) && a->squawk[0]) { if (b.n) sb_s(&b, "  "); sb_s(&b, a->squawk); }
            if (tisb) { if (b.n) sb_s(&b, "  "); sb_s(&b, "TIS-B"); }
            /* line 3: route */
            sb_init(&b, l3, sizeof(l3));
            if (lfm & LF_ROUTE) sb_s(&b, route_of(a));
            float lx = x + a->sr + 3 * V.dpr, ly = y - 1 * V.dpr, step = fonts[lf].ascent + 1 * V.dpr;
            {   /* skip a label that would cover one already drawn (the selected aircraft always keeps its own) */
                float bw = MAX(MAX(text_width(lfb, l1), text_width(lf, l2)), text_width(lf, l3));
                float bx0 = lx, by0 = ly - fonts[lfb].ascent, bx1 = lx + bw, by1 = ly + step * ((l2[0] != 0) + (l3[0] != 0)) + 2 * V.dpr;
                int clash = 0;
                for (int k = 0; k < nlab && !sel; k++)
                    if (bx0 < lab_box[k][2] && bx1 > lab_box[k][0] && by0 < lab_box[k][3] && by1 > lab_box[k][1]) { clash = 1; break; }
                if (clash) continue;
                if (nlab < 512) { lab_box[nlab][0] = bx0; lab_box[nlab][1] = by0; lab_box[nlab][2] = bx1; lab_box[nlab][3] = by1; nlab++; }
            }
            if (l1[0]) { draw_text_halo(FB, V.W, V.H, lfb, lx, ly, l1, dark_map ? RGB(240, 242, 248) : RGB(15, 15, 25), HALO, 1.3f * V.dpr); ly += step; }
            if (l2[0]) { draw_text_halo(FB, V.W, V.H, lf, lx, ly, l2, dark_map ? RGB(205, 208, 220) : RGB(45, 45, 60), HALO, 1.3f * V.dpr); ly += step; }
            if (l3[0]) draw_text_halo(FB, V.W, V.H, lf, lx, ly, l3, dark_map ? RGB(140, 180, 255) : RGB(40, 70, 140), HALO, 1.3f * V.dpr);
        }
    }
    if (n_clusters) draw_clusters();
}

static ac_t *ac_hit(float x, float y) {
    ac_t *best = 0;
    float bd = 1e9f;
    for (int i = 0; i < nac; i++) {
        ac_t *a = &acs[i];
        if (!a->drawn) continue;
        float dx = a->sx - x, dy = a->sy - y, d = dx * dx + dy * dy, r = a->sr + 6 * V.dpr;
        if (d < r * r && d < bd) { bd = d; best = a; }
    }
    return best;
}
