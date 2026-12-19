/* FIS-B (weather and notices on the 978 MHz UAT ground uplink): decoder, store and map layer.
 *
 * A port of html/fisb.js (RTCA DO-282 uplink, DO-267A product headers, DO-358
 * products) to C. The loader forwards each event of the readsbee bridge's
 * /fisb/events stream (one 552-byte encoded uplink as hex, see FISB.md) to
 * fisb_uplink(); the bridge first replays the uplinks it has cached, so the
 * map fills in at page load. Station and navaid positions come from
 * fisb_stations.js.
 */

#define FB_MIN 60000.0
static int fisb_on;                 /* config fisb=1: the loader has a stream */
static char fisb_stations_url[96];
static double wall_epoch;           /* Date.now() - performance.now() at page load */
static double fb_wall(void) { return wall_epoch + now_ms; }

/* map layers, Options; FL_DEFAULT is what a new visitor sees */
enum { FL_RADAR = 1, FL_LIGHTNING = 2, FL_CLOUDS = 4, FL_ICING = 8, FL_TURB = 16, FL_METAR = 32, FL_PIREP = 64, FL_AREAS = 128, FL_STATIONS = 256 };
#define FL_DEFAULT (FL_RADAR | FL_METAR | FL_PIREP | FL_AREAS | FL_STATIONS)
static u32 fisb_layers = FL_DEFAULT;
static int fisb_alt = 8000;         /* icing and turbulence level */
static int fisb_dirty;              /* something drawn changed */
static double fisb_dirty_ms;

static const char DLAC[] = "\x03" "ABCDEFGHIJKLMNOPQRSTUVWXYZ\x1A\t\x1E\n| !\"#$%&'()*+,-./0123456789:;<=>?";

/* ---- small text helpers ------------------------------------------------- */
typedef struct { char *p; u32 n, cap; } dstr_t;   /* growable string */
static void ds_c(dstr_t *s, char c) {
    if (s->n + 2 > s->cap) {
        u32 nc = s->cap ? s->cap * 2 : 256;
        char *np = xmalloc(nc);
        if (!np) return;
        if (s->p) { copy_bytes(np, s->p, s->n); xfree(s->p); }
        s->p = np; s->cap = nc;
    }
    s->p[s->n++] = c; s->p[s->n] = 0;
}
static char *sdup(const char *s, u32 n) {
    char *d = xmalloc(n + 1);
    if (!d) return 0;
    copy_bytes(d, s, n); d[n] = 0;
    return d;
}
/* trailing whitespace of any kind, like JavaScript's /\s+$/ */
static void trim_ws(char *s) { u32 n = slen(s); while (n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\n' || s[n - 1] == '\r')) s[--n] = 0; }
static int is_digit(char c) { return c >= '0' && c <= '9'; }
static int is_alnum(char c) { return is_digit(c) || (c >= 'A' && c <= 'Z'); }
static int is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }
static int num_n(const char *s, int n) { int v = 0; for (int i = 0; i < n; i++) v = v * 10 + (s[i] - '0'); return v; }
static int digits_at(const char *s, int n) { for (int i = 0; i < n; i++) if (!is_digit(s[i])) return 0; return 1; }
static const char *sfind(const char *h, const char *n) {
    u32 ln = slen(n);
    for (; *h; h++) { u32 i = 0; while (i < ln && h[i] == n[i]) i++; if (i == ln) return h; }
    return 0;
}

/* DLAC six-bit text; 28 is a run of spaces given by the next character */
static void dlac_into(dstr_t *out, const u8 *b, u32 len, u32 start, u32 n) {
    u32 end = MIN(len, start + n);
    int tab = 0;
    for (u32 i = start; i < end; i++) {
        int cs[2], nc = 1, m = (int)((i - start) % 3);
        if (m == 0) cs[0] = b[i] >> 2;
        else if (m == 1) cs[0] = ((b[i - 1] & 0x03) << 4) | (b[i] >> 4);
        else { cs[0] = ((b[i - 1] & 0x0F) << 2) | (b[i] >> 6); cs[1] = b[i] & 0x3F; nc = 2; }
        for (int k = 0; k < nc; k++) {
            int c = cs[k];
            if (tab) { for (int s = 0; s < c; s++) ds_c(out, ' '); tab = 0; }
            else if (c == 28) tab = 1;
            else ds_c(out, DLAC[c]);
        }
    }
    if (!out->p) ds_c(out, 0), out->n = 0;
}
/* short DLAC field without control characters, trimmed */
static void dlac_field(char *dst, u32 cap, const u8 *b, u32 len, u32 start, u32 n) {
    dstr_t s = { 0, 0, 0 };
    dlac_into(&s, b, len, start, n);
    u32 k = 0;
    for (u32 i = 0; i < s.n; i++) if ((u8)s.p[i] >= 0x20 && k + 1 < cap) dst[k++] = s.p[i];
    dst[k] = 0;
    char *p = dst; while (*p == ' ') p++;
    if (p != dst) scpy(dst, p, cap);
    trim_right(dst);
    xfree(s.p);
}

static u32 bits_get(const u8 *b, u32 len, u32 *bit, int n) {
    u32 v = 0;
    for (int i = 0; i < n; i++, (*bit)++) {
        u32 byte = *bit >> 3;
        v = v * 2 + (byte < len ? (b[byte] >> (7 - (*bit & 7))) & 1 : 0);
    }
    return v;
}
static double fb_angle(u32 raw, int bits, int is_lat) {
    double deg = raw * 360.0 / (double)(1u << bits);
    return is_lat ? (deg > 90 ? deg - 180 : deg) : (deg > 180 ? deg - 360 : deg);
}

/* ---- UTC calendar --------------------------------------------------------- */
static s64 days_from_civil(s64 y, int m, int d) {   /* m 1..12 */
    y -= m <= 2;
    s64 era = (y >= 0 ? y : y - 399) / 400;
    s64 yoe = y - era * 400;
    s64 doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    s64 doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}
static void civil_from_days(s64 z, s64 *y, int *m, int *d) {
    z += 719468;
    s64 era = (z >= 0 ? z : z - 146096) / 146097;
    s64 doe = z - era * 146097;
    s64 yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    s64 doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    s64 mp = (5 * doy + 2) / 153;
    *d = (int)(doy - (153 * mp + 2) / 5 + 1);
    *m = (int)(mp < 10 ? mp + 3 : mp - 9);
    *y = yoe + era * 400 + (*m <= 2);
}
/* Date.UTC(year, month0, day, h, mi, s) with month and day allowed to overflow */
static double utc_ms(s64 year, int month0, int day, int h, int mi, int s) {
    year += month0 >= 0 ? month0 / 12 : -((11 - month0) / 12);
    month0 = ((month0 % 12) + 12) % 12;
    s64 days = days_from_civil(year, month0 + 1, 1) + day - 1;
    return (double)days * 86400000.0 + h * 3600000.0 + mi * 60000.0 + s * 1000.0;
}
/* time nearest to ref with the given UTC fields (month and day 0 when missing) */
static double resolve_time(double ref, int month, int day, int hour, int minute, int second) {
    s64 days = (s64)floor_(ref / 86400000.0), ry; int rm, rd;
    civil_from_days(days, &ry, &rm, &rd);
    double best = -1;
    for (int k = -1; k <= 1; k++) {
        s64 year = ry + (month ? k : 0);
        int m0 = month ? month - 1 : rm - 1 + (day ? k : 0);
        double c = utc_ms(year, m0, day ? day : rd + k, hour, minute, second);
        if (day) {
            s64 cy; int cm, cd;
            civil_from_days((s64)floor_(c / 86400000.0), &cy, &cm, &cd);
            if (cd != day) continue;
        }
        if (best < 0 || fabs_(c - ref) < fabs_(best - ref)) best = c;
    }
    return best;
}
static void fmt_utc(sb_t *b, double ms, int with_day) {
    s64 days = (s64)floor_(ms / 86400000.0), y; int m, d;
    civil_from_days(days, &y, &m, &d);
    s64 r = (s64)(ms - (double)days * 86400000.0) / 60000;
    if (with_day) { if (m < 10) sb_c(b, '0'); sb_i(b, m); sb_c(b, '-'); if (d < 10) sb_c(b, '0'); sb_i(b, d); sb_c(b, ' '); }
    if (r / 60 < 10) sb_c(b, '0');
    sb_i(b, r / 60); sb_c(b, ':');
    if (r % 60 < 10) sb_c(b, '0');
    sb_i(b, r % 60); sb_c(b, 'Z');
}

/* ---- station and navaid positions (fisb_stations.js) ---------------------- */
typedef struct { u32 id; float lat, lon, var; } fpos_t;   /* id: up to 4 characters packed */
static fpos_t *fpos;
static u32 fpos_cap, fpos_n;
static fpos_t *navaids;
static u32 navaid_n;
static int stations_state;   /* 0 not asked, 1 asked, 2 loaded */
static u32 pack_id(const char *s, int n) { u32 v = 0; for (int i = 0; i < n && s[i]; i++) v = (v << 8) | (u8)s[i]; return v; }
static int b36(const char *s, int n) {
    int v = 0;
    for (int i = 0; i < n; i++) {
        char c = s[i];
        v = v * 36 + (c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'z' ? c - 'a' + 10 : c >= 'A' && c <= 'Z' ? c - 'A' + 10 : 0);
    }
    return v;
}
static void fpos_put(u32 id, float lat, float lon) {
    u32 h = addr_hash(id) & (fpos_cap - 1);
    while (fpos[h].id && fpos[h].id != id) h = (h + 1) & (fpos_cap - 1);
    fpos[h].id = id; fpos[h].lat = lat; fpos[h].lon = lon;
}
static const fpos_t *fpos_get(u32 id) {
    if (!fpos_cap || !id) return 0;
    u32 h = addr_hash(id) & (fpos_cap - 1);
    while (fpos[h].id) { if (fpos[h].id == id) return &fpos[h]; h = (h + 1) & (fpos_cap - 1); }
    return 0;
}
/* learned from NOTAM airport points */
#define FAIRPORTS 2048
static fpos_t fairports[FAIRPORTS];
static void airport_learn(const char *label, float lat, float lon) {
    u32 id = pack_id(label, 4);
    if (!id || slen(label) > 4) return;
    u32 h = addr_hash(id) & (FAIRPORTS - 1);
    for (u32 k = 0; k < FAIRPORTS; k++, h = (h + 1) & (FAIRPORTS - 1))
        if (!fairports[h].id || fairports[h].id == id) { fairports[h].id = id; fairports[h].lat = lat; fairports[h].lon = lon; return; }
}
static const fpos_t *airport_get(u32 id) {
    u32 h = addr_hash(id) & (FAIRPORTS - 1);
    for (u32 k = 0; k < FAIRPORTS && fairports[h].id; k++, h = (h + 1) & (FAIRPORTS - 1)) if (fairports[h].id == id) return &fairports[h];
    return 0;
}
static int station_pos(const char *id, float *lat, float *lon) {
    int n = (int)slen(id);
    if (n < 3 || n > 4) return 0;
    const fpos_t *p = fpos_get(pack_id(id, n));
    if (!p && n == 3) { char k[5] = { 'K', id[0], id[1], id[2], 0 }; p = fpos_get(pack_id(k, 4)); }
    if (!p) p = airport_get(pack_id(id, n));
    if (!p) return 0;
    *lat = p->lat; *lon = p->lon;
    return 1;
}
static int navaid_pos(const char *id, float *lat, float *lon, float *var) {
    if (slen(id) != 3) return 0;
    u32 k = pack_id(id, 3);
    for (u32 i = navaid_n; i-- > 0;) if (navaids[i].id == k) {   /* the last of a repeated id, as fisb.js's Map keeps */ *lat = navaids[i].lat; *lon = navaids[i].lon; *var = navaids[i].var; return 1; }
    return 0;
}
static int pireps_stale;   /* positions to work out again once the tables load */
static void stations_loaded(const char *buf, u32 len) {
    const char *p = buf, *e = buf + len;
    while (p < e && *p != '\'') p++;
    if (p >= e) return;
    const char *s = ++p;
    while (p < e && *p != '\'') p++;
    const char *end = p, *bar = s;
    while (bar < end && *bar != '|') bar++;
    u32 ns = (u32)(bar - s) / 10;
    fpos_cap = 16;
    while (fpos_cap < ns * 2) fpos_cap <<= 1;
    fpos = xcalloc(fpos_cap * sizeof(fpos_t));
    if (!fpos) { fpos_cap = 0; return; }
    for (u32 i = 0; i < ns; i++) {
        const char *r = s + i * 10;
        fpos_put(pack_id(r, 4), b36(r + 4, 3) / 100.0f - 90, b36(r + 7, 3) / 100.0f - 180);
    }
    if (bar < end) {
        const char *n0 = bar + 1;
        u32 nn = (u32)(end - n0) / 10;
        navaids = xmalloc(nn * sizeof(fpos_t) + 1);
        if (navaids) {
            for (u32 i = 0; i < nn; i++) {
                const char *r = n0 + i * 10;
                navaids[i].id = pack_id(r, 3);
                navaids[i].lat = b36(r + 3, 3) / 100.0f - 90;
                navaids[i].lon = b36(r + 6, 3) / 100.0f - 180;
                navaids[i].var = b36(r + 9, 1) * 1.5f - 21;
            }
            navaid_n = nn;
        }
    }
    stations_state = 2;
    pireps_stale = 1;
    fisb_dirty = 1;
}

/* ---- METAR flight category ------------------------------------------------- */
enum { CAT_NONE, CAT_VFR, CAT_MVFR, CAT_IFR, CAT_LIFR };
static int flight_category(const char *t) {
    const char *rmk = sfind(t, " RMK ");
    u32 n = rmk ? (u32)(rmk - t) : slen(t);
    double vis = -1, ceil = -1;
    int clear = 0;
    const char *prev = 0;
    for (u32 i = 0; i < n;) {
        while (i < n && t[i] == ' ') i++;
        u32 s = i;
        while (i < n && t[i] != ' ') i++;
        u32 l = i - s;
        const char *w = t + s;
        if (!l) break;
        if (l > 2 && w[l - 2] == 'S' && w[l - 1] == 'M') {
            int m = w[0] == 'M', k = m;
            int a = 0, b = 0, slash = 0, ok = 1, any = 0;
            for (; k < (int)l - 2; k++) {
                if (is_digit(w[k])) { if (slash) b = b * 10 + (w[k] - '0'); else a = a * 10 + (w[k] - '0'); any = 1; }
                else if (w[k] == '/' && !slash) slash = 1;
                else ok = 0;
            }
            if (ok && any && (!slash || b)) {
                vis = slash ? a / (double)b : a;
                if (slash && prev) { int pi = 0, pk = 0; for (; prev[pk] && prev[pk] != ' '; pk++) { if (!is_digit(prev[pk])) { pi = -1; break; } pi = pi * 10 + (prev[pk] - '0'); } if (pi > 0) vis += pi; }
                if (m) vis -= 0.01;
            }
        }
        int cl = (l >= 6 && (!__builtin_memcmp(w, "BKN", 3) || !__builtin_memcmp(w, "OVC", 3)) && digits_at(w + 3, 3)) ? 3
            : (l >= 5 && w[0] == 'V' && w[1] == 'V' && digits_at(w + 2, 3)) ? 2 : 0;
        if (cl) { double c = num_n(w + cl, 3) * 100.0; if (ceil < 0 || c < ceil) ceil = c; }
        if (!__builtin_memcmp(w, "CLR", 3) || !__builtin_memcmp(w, "SKC", 3) || !__builtin_memcmp(w, "FEW", 3) || !__builtin_memcmp(w, "SCT", 3)
            || !__builtin_memcmp(w, "NSC", 3) || (l >= 5 && !__builtin_memcmp(w, "CAVOK", 5)))
            if (s > 0) clear = 1;
        prev = w;
    }
    if (vis < 0 && ceil < 0 && !clear) return CAT_NONE;
    if ((ceil >= 0 && ceil < 500) || (vis >= 0 && vis < 1)) return CAT_LIFR;
    if ((ceil >= 0 && ceil < 1000) || (vis >= 0 && vis < 3)) return CAT_IFR;
    if ((ceil >= 0 && ceil <= 3000) || (vis >= 0 && vis <= 5)) return CAT_MVFR;
    return CAT_VFR;
}

/* ---- text products: METAR, TAF, PIREP, winds aloft -------------------------- */
enum { TK_METAR = 1, TK_TAF, TK_PIREP, TK_WINDS, TK_OTHER };
typedef struct {
    u8 kind, cat, has_pos, sev, urgent, used;
    char id[8];
    double time_ms, rx_ms, exp_ms;
    float lat, lon;
    u32 keyh;
    char *text;
} ftext_t;
static ftext_t *ftexts;
static u32 ftext_n, ftext_cap;
static s32 *ftext_hash;
static u32 ftext_hcap;

static u32 fnv_s(u32 h, const char *s) { for (; *s; s++) h = (h ^ (u8)*s) * 16777619u; return h; }
static u32 text_key(int kind, const char *id, const char *text, double time_ms) {
    u32 h = (2166136261u ^ (u32)kind) * 16777619u;
    if (kind == TK_PIREP) return fnv_s(h, text);
    h = fnv_s(h, id);
    if (kind == TK_WINDS) { s64 t = (s64)time_ms; for (int i = 0; i < 8; i++) h = (h ^ (u8)(t >> (8 * i))) * 16777619u; }
    return h;
}
static int text_same(const ftext_t *t, int kind, const char *id, const char *text, double time_ms) {
    if (t->kind != kind) return 0;
    if (kind == TK_PIREP) return seq(t->text, text);
    return seq(t->id, id) && (kind != TK_WINDS || t->time_ms == time_ms);
}
static void ftext_rehash(void) {
    u32 need = 64;
    while (need < ftext_n * 2 + 16) need <<= 1;
    if (need != ftext_hcap) { xfree(ftext_hash); ftext_hash = xmalloc(need * 4); ftext_hcap = ftext_hash ? need : 0; }
    for (u32 i = 0; i < ftext_hcap; i++) ftext_hash[i] = 0;
    for (u32 i = 0; i < ftext_n; i++) {
        u32 h = ftexts[i].keyh & (ftext_hcap - 1);
        while (ftext_hash[h]) h = (h + 1) & (ftext_hcap - 1);
        ftext_hash[h] = (s32)i + 1;
    }
}
static ftext_t *ftext_find(int kind, const char *id, const char *text, double time_ms, u32 keyh) {
    if (!ftext_hcap) return 0;
    for (u32 h = keyh & (ftext_hcap - 1); ftext_hash[h]; h = (h + 1) & (ftext_hcap - 1)) {
        ftext_t *t = &ftexts[ftext_hash[h] - 1];
        if (t->keyh == keyh && text_same(t, kind, id, text, time_ms)) return t;
    }
    return 0;
}
static ftext_t *metar_of(const char *id) { return ftext_find(TK_METAR, id, 0, 0, text_key(TK_METAR, id, 0, 0)); }
static ftext_t *taf_of(const char *id) { return ftext_find(TK_TAF, id, 0, 0, text_key(TK_TAF, id, 0, 0)); }

/* PIREP: "STN UA /OV ... /TM ... /FL ... /TB ... /IC ..." */
#define PF_N 11
static const char *pf_names[PF_N] = { "OV", "TM", "FL", "TP", "SK", "WX", "TA", "WV", "TB", "IC", "RM" };
typedef struct { char station[8]; int urgent, sev; char issued[12]; char f[PF_N][96]; int alt_ft; } pirep_t;
static void pirep_parse(const char *text, pirep_t *p) {
    zero_bytes(p, sizeof(*p));
    p->alt_ft = -1;
    char t[600]; u32 n = 0;
    int sp = 0;
    for (const char *s = text; *s && n + 1 < sizeof(t); s++) {
        if (is_space(*s)) { if (!sp) t[n++] = ' '; sp = 1; }
        else { t[n++] = *s; sp = 0; }
    }
    t[n] = 0;
    /* split at "/" followed by a field code and a space or the end, or by FL */
    int cut[PF_N * 2 + 2], nc = 0;
    for (u32 i = 0; i < n && nc < PF_N * 2; i++) {
        if (t[i] != '/') continue;
        int fld = t[i + 1] == 'F' && t[i + 2] == 'L';
        for (int k = 0; k < PF_N && !fld; k++)
            if (t[i + 1] == pf_names[k][0] && t[i + 2] == pf_names[k][1] && (t[i + 3] == ' ' || !t[i + 3])) fld = 1;
        if (fld) cut[nc++] = (int)i;
    }
    /* head: "... STN UA" or "STN UUA" before the first field */
    {
        int e = nc ? cut[0] : (int)n;
        while (e > 0 && t[e - 1] == ' ') e--;
        int ws = e; while (ws > 0 && t[ws - 1] != ' ') ws--;
        if ((e - ws == 2 && t[ws] == 'U' && t[ws + 1] == 'A') || (e - ws == 3 && t[ws] == 'U' && t[ws + 1] == 'U' && t[ws + 2] == 'A')) {
            p->urgent = e - ws == 3;
            int se = ws; while (se > 0 && t[se - 1] == ' ') se--;
            int ss = se; while (ss > 0 && t[ss - 1] != ' ') ss--;
            u32 k = 0;
            for (int i = ss; i < se && k + 1 < sizeof(p->station); i++) p->station[k++] = t[i];
            p->station[k] = 0;
        }
        for (int i = 0; i + 6 < e; i++)
            if (digits_at(t + i, 6) && t[i + 6] == 'Z' && (!i || t[i - 1] == ' ')) {
                sb_t b; sb_init(&b, p->issued, sizeof(p->issued));
                sb_c(&b, t[i]); sb_c(&b, t[i + 1]); sb_c(&b, ' '); sb_c(&b, t[i + 2]); sb_c(&b, t[i + 3]); sb_c(&b, ':'); sb_c(&b, t[i + 4]); sb_c(&b, t[i + 5]); sb_c(&b, 'Z');
                break;
            }
    }
    for (int c = 0; c < nc; c++) {
        int s = cut[c] + 1, e = c + 1 < nc ? cut[c + 1] : (int)n;
        int k = -1;
        for (int q = 0; q < PF_N; q++) if (t[s] == pf_names[q][0] && t[s + 1] == pf_names[q][1]) { k = q; break; }
        if (k < 0) continue;
        s += 2;
        while (s < e && t[s] == ' ') s++;
        while (e > s && t[e - 1] == ' ') e--;
        u32 m = 0;
        for (int i = s; i < e && m + 1 < sizeof(p->f[0]); i++) p->f[k][m++] = t[i];
        p->f[k][m] = 0;
    }
    const char *fl = p->f[2];
    u32 fll = slen(fl);
    if ((fll == 2 || fll == 3) && digits_at(fl, (int)fll)) p->alt_ft = num_n(fl, (int)fll) * 100;
    char hz[200]; sb_t b; sb_init(&b, hz, sizeof(hz)); sb_s(&b, p->f[8]); sb_c(&b, ' '); sb_s(&b, p->f[9]);
    p->sev = sfind(hz, "SEV") || sfind(hz, "EXTRM") || sfind(hz, "HVY") ? 3 : sfind(hz, "MOD") ? 2 : sfind(hz, "LGT") || sfind(hz, "TRACE") ? 1 : 0;
}
static const char *COMPASS16[16] = { "N", "NNE", "NE", "ENE", "E", "ESE", "SE", "SSE", "S", "SSW", "SW", "WSW", "W", "WNW", "NW", "NNW" };
static int locate(const char *id, float *lat, float *lon, float *var, int *has_var) {
    *has_var = 0;
    if (!id || !id[0]) return 0;
    if (navaid_pos(id, lat, lon, var)) { *has_var = 1; return 1; }
    return station_pos(id, lat, lon);
}
static float variation_at(float lat, float lon) {
    float best = 0, nd = 1e30f, cl = (float)cos_(lat * PI / 180);
    for (u32 i = 0; i < navaid_n; i++) {
        float dy = navaids[i].lat - lat, dx = (navaids[i].lon - lon) * cl, d = dx * dx + dy * dy;
        if (d < nd) { nd = d; best = navaids[i].var; }
    }
    return best;
}
static int pirep_position(const pirep_t *p, float *olat, float *olon) {
    const char *ov = p->f[0];
    u32 n = slen(ov);
    char id[8] = ""; double brg = 0, dist = 0;
    if (n >= 10 && digits_at(ov, 4) && ov[4] == 'N') {
        const char *w = ov + 5 + (ov[5] == ' ');
        if (digits_at(w, 5) && w[5] == 'W') { *olat = num_n(ov, 2) + num_n(ov + 2, 2) / 60.0f; *olon = -num_n(w, 3) - num_n(w + 3, 2) / 60.0f; return 1; }
    }
    /* "10 NE ABC", "10NM NE OF ABC" */
    int matched = 0;
    if (n && is_digit(ov[0])) {
        u32 i = 0; int d = 0;
        while (i < n && is_digit(ov[i])) d = d * 10 + (ov[i++] - '0');
        if (ov[i] == ' ') i++;
        const char *units[] = { "NM ", "SM ", "MILES ", "MILE ", "MI " };
        for (int k = 0; k < 5; k++) { u32 l = slen(units[k]); if (!__builtin_memcmp(ov + i, units[k], l)) { i += l; break; } }
        u32 ds = i;
        while (i < n && (ov[i] == 'N' || ov[i] == 'S' || ov[i] == 'E' || ov[i] == 'W') && i - ds < 3) i++;
        u32 dl = i - ds;
        if (dl && ov[i] == ' ') {
            i++;
            if (!__builtin_memcmp(ov + i, "OF ", 3)) i += 3;
            u32 is = i;
            while (i < n && is_alnum(ov[i])) i++;
            if (i == n && (i - is == 3 || i - is == 4)) {
                char dir[4] = { 0 }; copy_bytes(dir, ov + ds, dl);
                for (int k = 0; k < 16; k++) if (seq(dir, COMPASS16[k])) { brg = k * 22.5; dist = d; scpy(id, ov + is, sizeof(id)); matched = 1; }
            }
        }
    }
    if (!matched) {
        /* "ABC", "ABCD", "ABC090025": three characters first, as the lazy {3,4}? does */
        for (int l = 3; l <= 4 && !matched; l++) {
            if ((int)n < l) break;
            int ok = 1;
            for (int k = 0; k < l; k++) if (!is_alnum(ov[k])) ok = 0;
            if (!ok) continue;
            int j = l;
            if (ov[j] == ' ') j++;
            int b = 0, dd = 0;
            if (digits_at(ov + j, 6) && (int)n >= j + 6) { b = num_n(ov + j, 3); dd = num_n(ov + j + 3, 3); j += 6; }
            else j = l;
            if (is_alnum(ov[j])) {   /* (?![A-Z0-9]): retry without the space and digits */
                if (is_alnum(ov[l])) continue;
                j = l; b = dd = 0;
            }
            copy_bytes(id, ov, (u32)l); id[l] = 0;
            brg = b; dist = dd; matched = 1;
        }
    }
    float lat, lon, var; int hv;
    int got = matched && locate(id, &lat, &lon, &var, &hv);
    if (!got) { got = locate(p->station, &lat, &lon, &var, &hv); dist = 0; }
    if (!got) return 0;
    if (!dist) { *olat = lat; *olon = lon; return 1; }
    double course = (brg + (hv ? var : variation_at(lat, lon))) * PI / 180, s, c;
    sincos_(course, &s, &c);
    *olat = lat + (float)(dist * c / 60);
    *olon = lon + (float)(dist * s / 60 / cos_(lat * PI / 180));
    return 1;
}
static void pirep_locate(ftext_t *t) {
    pirep_t p;
    pirep_parse(t->text, &p);
    t->sev = (u8)p.sev; t->urgent = (u8)p.urgent;
    float lat, lon;
    t->has_pos = (u8)pirep_position(&p, &lat, &lon);
    if (t->has_pos) { t->lat = lat; t->lon = lon; }
}

static void store_text(const char *kind_s, const char *id, int day, int hour, int minute, const char *text, double now) {
    int kind = seq(kind_s, "METAR") || seq(kind_s, "SPECI") ? TK_METAR : seq(kind_s, "TAF") || !__builtin_memcmp(kind_s, "TAF.", 4) ? TK_TAF
        : seq(kind_s, "PIREP") ? TK_PIREP : seq(kind_s, "WINDS") || !__builtin_memcmp(kind_s, "WINDS.", 6) ? TK_WINDS : TK_OTHER;
    if (kind == TK_OTHER) return;
    double time_ms = resolve_time(now, 0, day, hour, minute, 0);
    u32 keyh = text_key(kind, id, text, time_ms);
    ftext_t *old = ftext_find(kind, id, text, time_ms, keyh);
    if (old && old->time_ms > time_ms) return;
    double exp = now + 120 * FB_MIN;
    if (kind == TK_METAR || kind == TK_PIREP) exp = time_ms + 120 * FB_MIN;
    else if (kind == TK_TAF) {
        exp = time_ms + 30 * 60 * FB_MIN;
        for (const char *q = text; *q; q++)
            if (digits_at(q, 4) && q[4] == '/' && digits_at(q + 5, 4) && (q == text || !is_alnum(q[-1])) && !is_alnum(q[9])) {
                int h2 = num_n(q + 7, 2);
                double end = resolve_time(time_ms + 15 * 60 * FB_MIN, 0, num_n(q + 5, 2), h2 % 24, 0, 0);
                exp = end + (h2 == 24 ? 1440 * FB_MIN : 0);
                break;
            }
    }
    if (old) {
        if (old->time_ms == time_ms && seq(old->text, text)) { old->rx_ms = now; old->exp_ms = exp; return; }
        xfree(old->text);
        old->text = sdup(text, slen(text));
        old->time_ms = time_ms; old->rx_ms = now; old->exp_ms = exp;
        if (kind == TK_METAR) old->cat = (u8)flight_category(text);
        if (kind == TK_PIREP) pirep_locate(old);
        fisb_dirty = 1;
        return;
    }
    if (ftext_n == ftext_cap) {
        u32 nc = ftext_cap ? ftext_cap * 2 : 1024;
        ftext_t *nb = xmalloc(nc * sizeof(ftext_t));
        if (!nb) return;
        if (ftexts) { copy_bytes(nb, ftexts, ftext_n * sizeof(ftext_t)); xfree(ftexts); }
        ftexts = nb; ftext_cap = nc;
    }
    ftext_t *t = &ftexts[ftext_n++];
    zero_bytes(t, sizeof(*t));
    t->kind = (u8)kind; t->keyh = keyh; t->used = 1;
    scpy(t->id, id, sizeof(t->id));
    t->time_ms = time_ms; t->rx_ms = now; t->exp_ms = exp;
    t->text = sdup(text, slen(text));
    if (!t->text) { ftext_n--; return; }
    if (kind == TK_METAR) t->cat = (u8)flight_category(text);
    if (kind == TK_PIREP) pirep_locate(t);
    if (ftext_n * 2 + 16 > ftext_hcap) ftext_rehash();
    else {
        u32 h = keyh & (ftext_hcap - 1);
        while (ftext_hash[h]) h = (h + 1) & (ftext_hcap - 1);
        ftext_hash[h] = (s32)ftext_n;
    }
    fisb_dirty = 1;
}

/* product 413: records "KIND ID DDHHMMZ text" separated by 0x1E or 0x03 */
static void decode_text(const u8 *d, u32 len, double now) {
    dstr_t s = { 0, 0, 0 };
    dlac_into(&s, d, len, 0, len);
    if (!s.p) return;
    char *p = s.p, *e = s.p + s.n;
    while (p < e) {
        char *r = p;
        while (p < e && *p != 0x1E && *p != 0x03) p++;
        *p = 0;
        p++;
        trim_ws(r);
        char *q = r, kind[12], id[12];
        u32 k = 0;
        while (*q && *q != ' ' && k + 1 < sizeof(kind)) kind[k++] = *q++;
        kind[k] = 0;
        if (*q != ' ' || !k) continue;
        q++;
        k = 0;
        while (*q && *q != ' ' && k + 1 < sizeof(id)) id[k++] = *q++;
        id[k] = 0;
        if (*q != ' ' || !k) continue;
        q++;
        if (!digits_at(q, 6) || q[6] != 'Z') continue;
        store_text(kind, id, num_n(q, 2), num_n(q + 2, 2), num_n(q + 4, 2), r, now);
    }
    xfree(s.p);
}

/* ---- text with graphic overlay: NOTAM, AIRMET, SIGMET, SUA, G-AIRMET, CWA, TFR ---- */
enum { SH_NONE, SH_POLYGON, SH_LINE, SH_POINT, SH_CIRCLE };
static const char *GA_ELEMENTS[8] = { "TFR", "TURB", "LLWS", "SFC", "ICING", "FRZLVL", "IFR", "MTN" };
static const char *GA_COND[9] = { "PCPN", "BR", "FG", "HZ", "FU", "BLSN", "CLDS", "DU", "ASH" };
typedef struct {
    u8 shape, record, agl, element;   /* element: index + 1 into GA_ELEMENTS, 0 none */
    u16 cond, npts;
    float lo, hi, clat, clon, rnm;
    double start_ms, stop_ms;
    float *pts;   /* lat, lon pairs */
    char label[12];
} fshape_t;
typedef struct {
    u16 pid, number; u8 year, used;
    char loc[8];
    char *text;
    fshape_t *shapes; u16 nshapes, capshapes;
    u64 from;
    double rx_ms, exp_ms;
    u32 keyh;
} freport_t;
#define MAX_REPORTS 4096
static freport_t *freports;
static u32 freport_n;

static const char *product_name(int pid) {
    switch (pid) {
    case 8: return "NOTAM"; case 11: return "AIRMET"; case 12: return "SIGMET"; case 13: return "SUA"; case 14: return "G-AIRMET";
    case 15: return "CWA"; case 16: return "NOTAM-TRA"; case 17: return "NOTAM-TMOA"; case 18: case 19: return "TFR";
    }
    return "Report";
}
static int is_twgo(int pid) { return pid == 8 || (pid >= 11 && pid <= 19); }
static u32 report_key(int pid, int year, int number, const char *loc) {
    u32 h = 2166136261u;
    h = (h ^ (u32)pid) * 16777619u; h = (h ^ (u32)year) * 16777619u; h = (h ^ (u32)number) * 16777619u; h = (h ^ (u32)(number >> 8)) * 16777619u;
    return fnv_s(h, loc);
}
static void shape_free(fshape_t *s) { xfree(s->pts); s->pts = 0; }
static void report_free(freport_t *r) {
    xfree(r->text);
    for (int i = 0; i < r->nshapes; i++) shape_free(&r->shapes[i]);
    xfree(r->shapes);
    zero_bytes(r, sizeof(*r));
}
static freport_t *report_find(u32 keyh, int pid, int year, int number, const char *loc) {
    for (u32 i = 0; i < freport_n; i++) {
        freport_t *r = &freports[i];
        if (r->used && r->keyh == keyh && r->pid == pid && r->year == year && r->number == number && seq(r->loc, loc)) return r;
    }
    return 0;
}
static freport_t *report_get(int pid, int year, int number, const char *loc, int station, double now) {
    u32 keyh = report_key(pid, year, number, loc);
    freport_t *r = report_find(keyh, pid, year, number, loc);
    if (!r) {
        if (!freports) freports = xcalloc(MAX_REPORTS * sizeof(freport_t));
        if (!freports) return 0;
        for (u32 i = 0; i < freport_n; i++) if (!freports[i].used) { r = &freports[i]; break; }
        if (!r) { if (freport_n >= MAX_REPORTS) return 0; r = &freports[freport_n++]; }
        zero_bytes(r, sizeof(*r));
        r->used = 1; r->keyh = keyh; r->pid = (u16)pid; r->year = (u8)year; r->number = (u16)number;
        scpy(r->loc, loc, sizeof(r->loc));
    }
    r->from |= 1ull << (station & 63);
    r->rx_ms = now; r->exp_ms = now + 60 * FB_MIN;
    return r;
}

static void decode_graphic(const u8 *d, u32 len, int pid, double now, int station, const char *loc) {
    if (len < 8) return;
    int number = ((d[1] & 0x3F) << 8) | d[2], year = d[3] >> 1, record = ((d[4] & 0x1E) >> 1) + 1;
    fshape_t s; zero_bytes(&s, sizeof(s));
    s.record = (u8)record;
    u32 i = 5;
    if (d[4] & 0x01) { dlac_field(s.label, sizeof(s.label), d, len, i, 9); i += 9; }
    else i += 2;
    if (i + 2 > len) return;
    int qual = d[i] & 0x40, param = d[i] & 0x20;
    if ((d[i] & 0x80) && pid == 14 && (d[i] & 0x1F) < 8) s.element = (u8)((d[i] & 0x1F) + 1);
    i += 2;
    if (qual && i + 3 <= len) { u32 bits = ((u32)d[i] << 16) | ((u32)d[i + 1] << 8) | d[i + 2]; s.cond = (u16)(bits & 0x1FF); i += 3; }
    if (param) i += 2;
    if (i + 2 > len) return;
    int appl = d[i] >> 6, tfmt = (d[i] >> 4) & 3, option = d[i] & 0x0F;
    int count = option ? (d[i + 1] & 0x3F) + 1 : 0;
    i += 2;
    for (int which = 1; which <= 2; which++) {
        if (!(appl & which)) continue;
        int mo = 0, dy = 0, hr = 0, mi = 0;
        if (tfmt == 1 && i < len) mo = d[i++];
        if ((tfmt == 1 || tfmt == 2) && i < len) dy = d[i++];
        if (tfmt && i + 2 <= len) { hr = d[i++]; mi = d[i++]; }
        if (!tfmt) continue;
        if (which == 1) s.start_ms = resolve_time(now, mo, dy, hr, mi, 0);
        else s.stop_ms = resolve_time(s.start_ms > 0 ? s.start_ms : now, mo, dy, hr, mi, 0);
    }
    /* vertices */
    static float vlat[128], vlon[128], valt[128];
    int nv = 0;
    float lo = 0, hi = 0, rlon = 0;
    for (int k = 0; k < count && nv < 128; k++) {
        if (option == 7 || option == 8) {
            if (i + 14 > len) break;
            u32 bit = i * 8;
            vlon[nv] = (float)fb_angle(bits_get(d, len, &bit, 18), 18, 0);
            vlat[nv] = (float)fb_angle(bits_get(d, len, &bit, 18), 18, 1);
            bits_get(d, len, &bit, 18); bits_get(d, len, &bit, 18);
            if (!nv) { lo = bits_get(d, len, &bit, 7) * 500.0f; hi = bits_get(d, len, &bit, 7) * 500.0f; rlon = bits_get(d, len, &bit, 9) * 0.2f; }
            nv++; i += 14;
        } else {
            if (i + 6 > len) break;
            u32 bit = i * 8;
            vlon[nv] = (float)fb_angle(bits_get(d, len, &bit, 19), 19, 0);
            vlat[nv] = (float)fb_angle(bits_get(d, len, &bit, 19), 19, 1);
            valt[nv] = bits_get(d, len, &bit, 10) * 100.0f;
            nv++; i += 6;
        }
    }
    s.agl = (u8)(option == 4 || option == 8 || option == 9 || option == 12);
    if (option == 7 || option == 8) {
        if (nv) { s.shape = SH_CIRCLE; s.clat = vlat[0]; s.clon = vlon[0]; s.rnm = rlon; s.lo = lo; s.hi = hi; }
    } else if (nv) {
        s.shape = option == 9 || option == 10 ? SH_POINT : option == 11 || option == 12 ? SH_LINE : SH_POLYGON;
        int half = nv / 2, doubled = nv % 2 == 0 && nv > 0;
        for (int k = half; k < nv && doubled; k++) if (vlat[k] != vlat[k - half] || vlon[k] != vlon[k - half]) doubled = 0;
        int np = doubled ? half : nv;
        s.pts = xmalloc((u32)np * 2 * sizeof(float));
        if (!s.pts) return;
        for (int k = 0; k < np; k++) { s.pts[2 * k] = vlat[k]; s.pts[2 * k + 1] = vlon[k]; }
        s.npts = (u16)np;
        s.lo = MIN(valt[0], valt[nv - 1]); s.hi = MAX(valt[0], valt[nv - 1]);
    }
    if (s.shape == SH_POINT && s.label[0]) airport_learn(s.label, s.pts[0], s.pts[1]);
    freport_t *r = report_get(pid, year, number, loc, station, now);
    if (!r) { shape_free(&s); return; }
    int at = -1;
    for (int k = 0; k < r->nshapes; k++) if (r->shapes[k].record == record) { at = k; break; }
    if (at >= 0) {
        fshape_t *o = &r->shapes[at];
        int same = o->shape == s.shape && o->npts == s.npts && o->start_ms == s.start_ms && o->stop_ms == s.stop_ms && o->lo == s.lo && o->hi == s.hi
            && o->element == s.element && (!s.npts || !__builtin_memcmp(o->pts, s.pts, s.npts * 2 * sizeof(float)));
        if (same) { shape_free(&s); return; }
        shape_free(o);
        *o = s;
    } else {
        if (r->nshapes == r->capshapes) {
            u16 nc = (u16)(r->capshapes ? r->capshapes * 2 : 4);
            fshape_t *nb = xmalloc(nc * sizeof(fshape_t));
            if (!nb) { shape_free(&s); return; }
            if (r->shapes) { copy_bytes(nb, r->shapes, r->nshapes * sizeof(fshape_t)); xfree(r->shapes); }
            r->shapes = nb; r->capshapes = nc;
        }
        int k = r->nshapes++;
        while (k > 0 && r->shapes[k - 1].record > record) { r->shapes[k] = r->shapes[k - 1]; k--; }
        r->shapes[k] = s;
    }
    fisb_dirty = 1;
}

static void decode_twgo(const u8 *d, u32 len, int pid, double now, int station) {
    if (len < 6) return;
    char loc[8];
    dlac_field(loc, sizeof(loc), d, len, 2, 3);
    int format = d[0] >> 4, count = d[1] >> 4;
    u32 i = 6;
    for (int k = 0; k < count && i + 5 <= len; k++) {
        if (format == 2) {
            u32 l = ((u32)d[i] << 8) | d[i + 1];
            if (l < 5) break;
            int number = (d[i + 2] << 6) | (d[i + 3] >> 2), year = ((d[i + 3] & 3) << 5) | (d[i + 4] >> 3), active = !!(d[i + 4] & 4);
            dstr_t s = { 0, 0, 0 };
            dlac_into(&s, d, len, i + 5, l - 5);
            u32 w = 0;
            for (u32 q = 0; q < s.n; q++) { u8 c = (u8)s.p[q]; if (c >= 0x20 || c == '\t' || c == '\n') s.p[w++] = (char)c; }
            if (s.p) { s.p[w] = 0; trim_ws(s.p); }
            freport_t *r = report_get(pid, year, number, loc, station, now);
            if (r) {
                if (!active) report_free(r), fisb_dirty = 1;
                else if (!r->text || !seq(r->text, s.p ? s.p : "")) {
                    xfree(r->text);
                    r->text = sdup(s.p ? s.p : "", s.p ? slen(s.p) : 0);
                    fisb_dirty = 1;
                }
            }
            xfree(s.p);
            i += l;
        } else if (format == 8) {
            u32 l = ((u32)d[i] << 2) | (d[i + 1] >> 6);
            if (l < 9) break;
            decode_graphic(d + i, MIN(len - i, l), pid, now, station, loc);
            i += l;
        } else break;
    }
}

/* current report list: drop reports this station no longer sends */
static void decode_crl(const u8 *d, u32 len, int station) {
    if (len < 4) return;
    int pid = (d[0] << 3) | (d[1] >> 5), tfr = !!(d[1] & 0x10), overflow = !!(d[1] & 0x02);
    u32 i = 3;
    if (d[1] & 0x01) i = 6;
    if (i >= len || tfr || overflow) return;
    int count = d[i++];
    static u32 listed[256];
    int nl = 0;
    for (int k = 0; k < count && i + 3 <= len && nl < 256; k++, i += 3)
        listed[nl++] = ((u32)(d[i] & 0x7F) << 16) | ((u32)(d[i + 1] & 0x3F) << 8) | d[i + 2];
    u64 bit = 1ull << (station & 63);
    for (u32 r = 0; r < freport_n; r++) {
        freport_t *p = &freports[r];
        if (!p->used || p->pid != pid || !(p->from & bit)) continue;
        u32 key = ((u32)p->year << 16) | p->number;
        int found = 0;
        for (int k = 0; k < nl && !found; k++) found = listed[k] == key;
        if (found) continue;
        p->from &= ~bit;
        if (!p->from) { report_free(p); fisb_dirty = 1; }
    }
}

/* ---- gridded products ------------------------------------------------------- */
static const u16 grid_pids[8] = { 63, 64, 70, 71, 84, 90, 91, 103 };
static const u8 grid_keep_min[8] = { 75, 75, 105, 105, 105, 105, 105, 75 };
static int grid_index(int pid) { for (int i = 0; i < 8; i++) if (grid_pids[i] == pid) return i; return -1; }
typedef struct { u32 block; u8 gi, scale, south, has_bins; u16 alt; double time_ms, exp_ms; u8 bins[128]; } fblock_t;
/* Every version of every block is kept (up to GRID_FRAMES product times per
 * grid), so the map can show any recent frame. fblocks holds the versions,
 * fver_hash finds one by (grid, block, altitude, time); the view picks the
 * version drawn for each block at the frame shown (fisb_frame_ms, 0 = live). */
#define GRID_FRAMES 30
static fblock_t *fblocks;
static u32 fblock_n, fblock_cap;
static s32 *fver_hash;
static u32 fver_hcap;
static u32 block_key(int gi, u32 block, int alt) { return addr_hash(block * 8 + (u32)gi) ^ (u32)alt * 2654435761u; }
static u32 ver_key(int gi, u32 block, int alt, double t) { return block_key(gi, block, alt) ^ addr_hash((u32)(t / 1000)); }
static void fver_rehash(void) {
    u32 need = 256;
    while (need < fblock_n * 2 + 16) need <<= 1;
    if (need != fver_hcap) { xfree(fver_hash); fver_hash = xmalloc(need * 4); fver_hcap = fver_hash ? need : 0; }
    for (u32 i = 0; i < fver_hcap; i++) fver_hash[i] = 0;
    for (u32 i = 0; i < fblock_n; i++) {
        u32 h = ver_key(fblocks[i].gi, fblocks[i].block, fblocks[i].alt, fblocks[i].time_ms) & (fver_hcap - 1);
        while (fver_hash[h]) h = (h + 1) & (fver_hcap - 1);
        fver_hash[h] = (s32)i + 1;
    }
}
static fblock_t *fver_find(int gi, u32 block, int alt, double t) {
    if (!fver_hcap) return 0;
    for (u32 h = ver_key(gi, block, alt, t) & (fver_hcap - 1); fver_hash[h]; h = (h + 1) & (fver_hcap - 1)) {
        fblock_t *b = &fblocks[fver_hash[h] - 1];
        if (b->gi == gi && b->block == block && b->alt == alt && b->time_ms == t) return b;
    }
    return 0;
}

/* the view: for each block, the newest version at or before a time */
static double fisb_frame_ms;         /* frame shown; 0 = live */
static s32 *fview_hash;
static u32 fview_hcap, *fview, fview_n, fview_cap;
static int fview_valid;
/* lim[gi]: 0 = any version; below: versions older than lim, else versions current at lim */
static void fview_build(const double *lim, int below) {
    u32 need = 256;
    while (need < fblock_n * 2 + 16) need <<= 1;
    if (need != fview_hcap) { xfree(fview_hash); fview_hash = xmalloc(need * 4); fview_hcap = fview_hash ? need : 0; }
    if (fblock_n > fview_cap) { xfree(fview); fview_cap = fblock_n + 1024; fview = xmalloc(fview_cap * 4); }
    fview_n = 0;
    if (!fview_hcap || !fview) return;
    for (u32 i = 0; i < fview_hcap; i++) fview_hash[i] = 0;
    for (u32 i = 0; i < fblock_n; i++) {
        fblock_t *b = &fblocks[i];
        double L = lim[b->gi];
        if (L > 0 && (below ? b->time_ms >= L : b->time_ms > L || b->exp_ms <= L)) continue;
        u32 h = block_key(b->gi, b->block, b->alt) & (fview_hcap - 1);
        for (;; h = (h + 1) & (fview_hcap - 1)) {
            if (!fview_hash[h]) { fview_hash[h] = (s32)i + 1; break; }
            fblock_t *o = &fblocks[fview_hash[h] - 1];
            if (o->gi == b->gi && o->block == b->block && o->alt == b->alt) {
                if (b->time_ms > o->time_ms) fview_hash[h] = (s32)i + 1;
                break;
            }
        }
    }
    for (u32 h = 0; h < fview_hcap; h++) if (fview_hash[h]) fview[fview_n++] = (u32)fview_hash[h] - 1;
}
static void fview_update(void) {
    if (fview_valid) return;
    double lim[8];
    for (int g = 0; g < 8; g++) lim[g] = fisb_frame_ms;
    fview_build(lim, 0);
    fview_valid = 1;
}
/* the block drawn at (grid, block, altitude) in the current view */
static fblock_t *fblock_find(int gi, u32 block, int alt) {
    fview_update();
    if (!fview_hcap) return 0;
    for (u32 h = block_key(gi, block, alt) & (fview_hcap - 1); fview_hash[h]; h = (h + 1) & (fview_hcap - 1)) {
        fblock_t *b = &fblocks[fview_hash[h] - 1];
        if (b->gi == gi && b->block == block && b->alt == alt) return b;
    }
    return 0;
}

/* distinct product times of one grid, ascending; returns the count */
static int grid_times(int gi, double *out, int max) {
    int n = 0;
    for (u32 i = 0; i < fblock_n; i++) {
        if (fblocks[i].gi != gi) continue;
        double t = fblocks[i].time_ms;
        int k = 0;
        while (k < n && out[k] < t) k++;
        if (k < n && out[k] == t) continue;
        if (n == max) { if (k == 0) continue; for (int j = 0; j < k - 1; j++) out[j] = out[j + 1]; out[k - 1] = t; continue; }
        for (int j = n; j > k; j--) out[j] = out[j - 1];
        out[k] = t; n++;
    }
    return n;
}

/* Drops versions that no kept frame shows: past the newest GRID_FRAMES
 * product times of its grid, a block keeps only its newest older version. */
static void grid_prune(void) {
    double lim[8], t[GRID_FRAMES + 1];
    int any = 0;
    for (int g = 0; g < 8; g++) {
        int n = grid_times(g, t, GRID_FRAMES + 1);
        lim[g] = n > GRID_FRAMES ? t[n - GRID_FRAMES] : 0;
        any |= lim[g] > 0;
    }
    if (!any) return;
    fview_build(lim, 1);   /* the newest older version of each block */
    u8 *keep = xcalloc(fblock_n ? fblock_n : 1);
    if (!keep) return;
    for (u32 i = 0; i < fview_n; i++) keep[fview[i]] = 1;
    u32 w = 0;
    for (u32 i = 0; i < fblock_n; i++) {
        double L = lim[fblocks[i].gi];
        if (L > 0 && fblocks[i].time_ms < L && !keep[i]) continue;
        if (w != i) fblocks[w] = fblocks[i];
        w++;
    }
    xfree(keep);
    if (w != fblock_n) { fblock_n = w; fver_rehash(); }
    fview_valid = 0;
}

static double grid_newest[8];
static void store_block(int gi, u32 block, int scale, int south, int alt, const u8 *bins, double time_ms, double now) {
    fblock_t *b = fver_find(gi, block, alt, time_ms);
    if (b) { b->exp_ms = time_ms + grid_keep_min[gi] * FB_MIN; return; }
    if (fblock_n == fblock_cap) {
        u32 nc = fblock_cap ? fblock_cap * 2 : 1024;
        fblock_t *nb = xmalloc(nc * sizeof(fblock_t));
        if (!nb) return;
        if (fblocks) { copy_bytes(nb, fblocks, fblock_n * sizeof(fblock_t)); xfree(fblocks); }
        fblocks = nb; fblock_cap = nc;
    }
    b = &fblocks[fblock_n++];
    b->gi = (u8)gi; b->block = block; b->alt = (u16)alt;
    b->scale = (u8)scale; b->south = (u8)south;
    b->has_bins = bins != 0;
    if (bins) copy_bytes(b->bins, bins, 128);
    b->time_ms = time_ms; b->exp_ms = time_ms + grid_keep_min[gi] * FB_MIN;
    if (fblock_n * 2 + 16 > fver_hcap) fver_rehash();
    else {
        u32 h = ver_key(gi, block, alt, time_ms) & (fver_hcap - 1);
        while (fver_hash[h]) h = (h + 1) & (fver_hcap - 1);
        fver_hash[h] = (s32)fblock_n;
    }
    if (time_ms > grid_newest[gi]) grid_newest[gi] = time_ms;
    (void)now;
    fview_valid = 0;
    fisb_dirty = 1;
}
static void decode_grid(const u8 *d, u32 len, int pid, double time_ms, double now) {
    int gi = grid_index(pid);
    if (gi < 0 || len < 4) return;
    u32 block = ((u32)(d[0] & 0x0F) << 16) | ((u32)d[1] << 8) | d[2];
    int scale = (d[0] >> 4) & 3, south = !!(d[0] & 0x40), alt = 0;
    if (pid == 70 || pid == 71 || pid == 90 || pid == 91) {
        alt = ((d[0] >> 4) & 7) * 2000 + (pid == 70 || pid == 90 ? 2000 : 18000);
        scale = 1; south = 0;
    }
    if (!(d[0] & 0x80)) {   /* empty blocks: this one and one bit for each that follows */
        int step = scale == 1 ? 5 : scale == 2 ? 9 : 1, n = d[3] & 0x0F;
        store_block(gi, block, scale, south, alt, 0, time_ms, now);
        for (int bit = 0; bit < 4 + n * 8; bit++) {
            u32 byte = 4 + ((bit - 4) >> 3);
            int set = bit < 4 ? d[3] & (0x10 << bit) : byte < len && (d[byte] & (1 << ((bit - 4) & 7)));
            if (set) store_block(gi, block + (u32)(bit + 1) * (u32)step, scale, south, alt, 0, time_ms, now);
        }
        return;
    }
    u8 bins[128];
    zero_bytes(bins, sizeof(bins));
    u32 n = 0;
    for (u32 i = 3; i < len && n < 128;) {
        u32 run; u8 value;
        if (pid == 63 || pid == 64) { run = (d[i] >> 3) + 1u; value = d[i] & 7; i++; }
        else if (pid == 103) { run = (d[i] >> 4) + (d[i] == 0xF8 ? 17u : 1u); value = d[i] & 7; i++; }
        else if (pid == 70 || pid == 71) { if (i + 1 >= len) break; run = d[i] + 1u; value = d[i + 1]; i += 2; }
        else if (d[i] >> 4 == 0x0E) { if (i + 1 >= len) break; run = d[i + 1] + 1u; value = d[i] & 0x0F; i += 2; }
        else { run = (d[i] >> 4) + 1u; value = d[i] & 0x0F; i++; }
        for (u32 k = 0; k < run && n < 128; k++) bins[n++] = value;
    }
    store_block(gi, block, scale, south, alt, bins, time_ms, now);
}

/* ---- uplinks, frames and segmented files -------------------------------------- */
typedef struct { double lat, lon, rx_ms; float rssi; u32 uplinks; int site; u8 used; } fstation_t;
#define MAX_FSTATIONS 63
static fstation_t fstations[MAX_FSTATIONS];
static u32 fisb_uplinks;
static double fisb_last_ms;

typedef struct { u16 pid, fid, n; u8 used; u8 *part[64]; u16 plen[64]; double exp_ms; } fseg_t;
#define MAX_SEGS 24
static fseg_t fsegs[MAX_SEGS];
static void seg_free(fseg_t *s) { for (int i = 0; i < 64; i++) { xfree(s->part[i]); s->part[i] = 0; } s->used = 0; }

static void ingest_product(int pid, const u8 *d, u32 len, int month, int day, int hour, int minute, int second, double now, int station) {
    if (pid == 413) decode_text(d, len, now);
    else if (is_twgo(pid)) decode_twgo(d, len, pid, now, station);
    else if (grid_index(pid) >= 0) decode_grid(d, len, pid, resolve_time(now, month, day, hour, minute, second), now);
}

static void ingest_apdu(const u8 *d, u32 len, double now, int station) {
    u32 bit = 3;
    int pid = (int)bits_get(d, len, &bit, 11), segmented = (int)bits_get(d, len, &bit, 1), topt = (int)bits_get(d, len, &bit, 2);
    int month = 0, day = 0, second = 0;
    u32 bits = 17 + (topt & 2 ? 9 : 0) + 11;
    if (topt & 2) { month = (int)bits_get(d, len, &bit, 4); day = (int)bits_get(d, len, &bit, 5); }
    int hour = (int)bits_get(d, len, &bit, 5), minute = (int)bits_get(d, len, &bit, 6);
    if (topt & 1) { second = (int)bits_get(d, len, &bit, 6); bits += 6; }
    int fid = 0, flen = 0, num = 0;
    if (segmented) { fid = (int)bits_get(d, len, &bit, 10); flen = (int)bits_get(d, len, &bit, 9); num = (int)bits_get(d, len, &bit, 9); bits += 28; }
    u32 off = (bits + 7) >> 3;
    if (off > len) return;
    const u8 *p = d + off;
    u32 pl = len - off;
    if (!segmented) { ingest_product(pid, p, pl, month, day, hour, minute, second, now, station); return; }
    if (flen < 1 || flen > 64 || num < 1 || num > flen) return;
    fseg_t *s = 0, *free_s = 0, *oldest = &fsegs[0];
    for (int i = 0; i < MAX_SEGS; i++) {
        if (fsegs[i].used && fsegs[i].pid == pid && fsegs[i].fid == fid) { s = &fsegs[i]; break; }
        if (!fsegs[i].used && !free_s) free_s = &fsegs[i];
        if (fsegs[i].exp_ms < oldest->exp_ms) oldest = &fsegs[i];
    }
    if (s && s->n != flen) { seg_free(s); free_s = s; s = 0; }
    if (!s) {
        s = free_s ? free_s : oldest;
        if (s->used) seg_free(s);
        s->used = 1; s->pid = (u16)pid; s->fid = (u16)fid; s->n = (u16)flen;
    }
    s->exp_ms = now + 5 * FB_MIN;
    if (!s->part[num - 1]) {
        s->part[num - 1] = xmalloc(pl + 1);
        if (!s->part[num - 1]) return;
        copy_bytes(s->part[num - 1], p, pl);
        s->plen[num - 1] = (u16)pl;
    }
    for (int i = 0; i < flen; i++) if (!s->part[i]) return;
    /* all parts: text/graphic products repeat their 6-byte record header in every part */
    u32 skip = is_twgo(pid) ? 6 : 0, total = 0;
    for (int i = 0; i < flen; i++) total += s->plen[i] - (i && s->plen[i] >= skip ? skip : 0);
    u8 *all = xmalloc(total + 1);
    if (all) {
        u32 at = 0;
        for (int i = 0; i < flen; i++) {
            u32 sk = i && s->plen[i] >= skip ? skip : 0;
            copy_bytes(all + at, s->part[i] + sk, s->plen[i] - sk);
            at += s->plen[i] - sk;
        }
        ingest_product(pid, all, total, month, day, hour, minute, second, now, station);
        xfree(all);
    }
    seg_free(s);
}

static int station_index(double lat, double lon, double now, int site) {
    if (!lat && !lon) return 63;
    double la = round_(lat * 1e4) / 1e4, lo = round_(lon * 1e4) / 1e4;
    int free_i = -1, oldest = 0;
    for (int i = 0; i < MAX_FSTATIONS; i++) {
        if (fstations[i].used && fstations[i].lat == la && fstations[i].lon == lo) { fstations[i].rx_ms = now; fstations[i].uplinks++; return i; }
        if (!fstations[i].used && free_i < 0) free_i = i;
        if (fstations[i].rx_ms < fstations[oldest].rx_ms) oldest = i;
    }
    int i = free_i >= 0 ? free_i : oldest;
    fstations[i].used = 1; fstations[i].lat = la; fstations[i].lon = lo; fstations[i].rx_ms = now; fstations[i].uplinks = 1; fstations[i].site = site;
    fisb_dirty = 1;
    return i;
}

static void fisb_expire(double now) {
    int changed = 0;
    for (int i = 0; i < MAX_SEGS; i++) if (fsegs[i].used && fsegs[i].exp_ms <= now) seg_free(&fsegs[i]);
    for (int i = 0; i < MAX_FSTATIONS; i++) if (fstations[i].used && now - fstations[i].rx_ms > 5 * FB_MIN) { fstations[i].used = 0; changed = 1; }
    u32 w = 0;
    for (u32 i = 0; i < ftext_n; i++) {
        if (ftexts[i].exp_ms <= now) { xfree(ftexts[i].text); changed = 1; continue; }
        ftexts[w++] = ftexts[i];
    }
    if (w != ftext_n) { ftext_n = w; ftext_rehash(); }
    for (u32 i = 0; i < freport_n; i++) {
        freport_t *r = &freports[i];
        if (!r->used) continue;
        int all_stopped = r->nshapes > 0;
        for (int k = 0; k < r->nshapes && all_stopped; k++) all_stopped = r->shapes[k].stop_ms > 0 && r->shapes[k].stop_ms <= now;
        if (r->exp_ms <= now || all_stopped) { report_free(r); changed = 1; }
    }
    w = 0;
    for (u32 i = 0; i < fblock_n; i++) { if (fblocks[i].exp_ms <= now) { changed = 1; continue; } fblocks[w++] = fblocks[i]; }
    if (w != fblock_n) { fblock_n = w; fver_rehash(); fview_valid = 0; }
    grid_prune();
    if (changed) fisb_dirty = 1;
}

/* one 432-byte de-interleaved uplink payload */
static void fisb_payload(const u8 *p, double now) {
    fisb_uplinks++;
    fisb_last_ms = now;
    double lat = fb_angle(((u32)p[0] << 15) | ((u32)p[1] << 7) | (p[2] >> 1), 24, 1);
    double lon = fb_angle(((u32)(p[2] & 1) << 23) | ((u32)p[3] << 15) | ((u32)p[4] << 7) | (p[5] >> 1), 24, 0);
    int app_valid = !!(p[6] & 0x20);
    int station = station_index(lat, lon, now, p[7] >> 4);
    if (!app_valid) return;
    for (u32 i = 8; i + 2 <= 432;) {
        u32 l = ((u32)p[i] << 1) | (p[i + 1] >> 7);
        int type = p[i + 1] & 0x0F;
        if (!l || i + 2 + l > 432) break;
        if (type == 0) ingest_apdu(p + i + 2, l, now, station);
        else if (type == 14) decode_crl(p + i + 2, l, station);
        i += 2 + l;
    }
}

static int hexv(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }
static char fisb_hex[1200];
static double fisb_last_expire;

/* the loader wrote one event's hex into fisb_hex */
static void fisb_uplink(u32 len, double received_ms) {
    if (len != 1104) return;
    u8 enc[552], pay[432];
    for (u32 i = 0; i < 552; i++) {
        int a = hexv(fisb_hex[2 * i]), b = hexv(fisb_hex[2 * i + 1]);
        if (a < 0 || b < 0) return;
        enc[i] = (u8)(a << 4 | b);
    }
    for (int block = 0; block < 6; block++)
        for (int i = 0; i < 72; i++) pay[block * 72 + i] = enc[i * 6 + block];
    double now = received_ms > 0 ? received_ms : fb_wall();
    fisb_payload(pay, now);
    if (now - fisb_last_expire > 10000 || now < fisb_last_expire) { fisb_last_expire = now; fisb_expire(fb_wall()); }
}
