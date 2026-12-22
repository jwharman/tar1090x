/* Traffic replay and the statistics series.
 *
 * Every aircraft position from the trail history (history.h) and from each
 * aircraft.json update is kept here, at most one point every 4 s per
 * aircraft, for as long as the trail history setting reaches back (at least an
 * hour). The replay shows the map at any moment in that window: for each
 * aircraft the two points around that time are interpolated, and its track and
 * speed are worked out from them.
 *
 * While the replay is on, the drawing, the list and the hit tests use a second
 * aircraft table built every frame (rp_acs), swapped in by view_begin() and
 * out by view_end(), so aircraft.json updates keep going into the live table.
 *
 * The airport board page (boardpage.h) replays too, at a time it chooses and from
 * history chunks it hands over itself, which can lie days back (rp_page). */

typedef struct { float t, mx, my, alt; } rp_pt;   /* t: s after rp_base; alt as ac_alt_key */
typedef struct { float t0, t1; char flight[10]; } rp_cs;   /* a callsign, and from when to when it was sent */
#define RP_CS 6
typedef struct {
    u32 addr;
    char hex[8], flight[10], type[8];
    rp_cs cs[RP_CS]; u8 ncs;        /* its callsigns, oldest first: an aircraft flies several flights a day */
    u8 shaped, shape; float shape_scale;
    /* from the aircraft database for aircraft no longer received */
    char reg[16], type_long[48];
    u8 db_state, db_level, military;
    rp_pt *p; u32 n, cap;
    u32 proc;                       /* points before this are checked for arrivals and departures (airports.h) */
    u8 fin_on, fin_end; u16 fin_ap, fin_rwy; float fin_t, fin_min;   /* on final (airports.h: go-arounds) */
    u8 ga_on; u16 ga_ap; float ga_t;   /* its last go-around */
} rp_id;
#define RP_IDS 4096
#define RP_MAX_POINTS 900000u
#define RP_GAP 4.0f                 /* s between kept points */
static rp_id *rp_ids;
static s32 rp_ihash[RP_IDS * 2];
static int rp_nid;
static double rp_base;              /* unix s */
static u32 rp_total;
static int rp_page;                 /* the board page's replay */

static rp_id *rp_get(u32 addr, const char *hex) {
    if (!rp_ids) { rp_ids = xcalloc(RP_IDS * sizeof(rp_id)); if (!rp_ids) return 0; }
    u32 h = addr_hash(addr) & (RP_IDS * 2 - 1);
    while (rp_ihash[h]) {
        rp_id *r = &rp_ids[rp_ihash[h] - 1];
        if (r->addr == addr) return r;
        h = (h + 1) & (RP_IDS * 2 - 1);
    }
    if (rp_nid >= RP_IDS) return 0;
    rp_id *r = &rp_ids[rp_nid++];
    r->addr = addr;
    scpy(r->hex, hex, sizeof(r->hex));
    rp_ihash[h] = rp_nid;
    return r;
}

/* the callsign f was sent at t: positions come in any order (history after live) */
static void rp_callsign(rp_id *r, float t, const char *f) {
    int k = 0;   /* the first that begins after t */
    while (k < r->ncs && r->cs[k].t0 <= t) k++;
    if (k > 0 && seq(r->cs[k - 1].flight, f)) { r->cs[k - 1].t1 = MAX(r->cs[k - 1].t1, t); return; }
    if (k > 0 && t <= r->cs[k - 1].t1) return;   /* within another's time: a bad decode */
    if (k < r->ncs && seq(r->cs[k].flight, f)) { r->cs[k].t0 = t; return; }
    if (r->ncs == RP_CS) {   /* full: the oldest goes */
        if (!k) return;
        for (int i = 1; i < RP_CS; i++) r->cs[i - 1] = r->cs[i];
        r->ncs--; k--;
    }
    for (int i = r->ncs; i > k; i--) r->cs[i] = r->cs[i - 1];
    r->cs[k].t0 = r->cs[k].t1 = t; scpy(r->cs[k].flight, f, sizeof(r->cs[k].flight));
    r->ncs++;
}
/* the callsign it had at t (seconds after rp_base): the one sent then, else the nearest in time */
static const char *rp_flight_at(const rp_id *r, float t) {
    const char *best = r->flight; float d = 1e30f;
    for (int i = 0; i < r->ncs; i++) {
        float e = t < r->cs[i].t0 ? r->cs[i].t0 - t : t > r->cs[i].t1 ? t - r->cs[i].t1 : 0;
        if (e < d) { d = e; best = r->cs[i].flight; }
    }
    return best;
}
static const rp_id *rp_find(u32 addr) {
    for (u32 h = addr_hash(addr) & (RP_IDS * 2 - 1); rp_ids && rp_ihash[h]; h = (h + 1) & (RP_IDS * 2 - 1))
        if (rp_ids[rp_ihash[h] - 1].addr == addr) return &rp_ids[rp_ihash[h] - 1];
    return 0;
}

static void rp_add(u32 addr, const char *hex, const char *flight, const char *type, double t_unix, double lat, double lon, float alt) {
    if (t_unix <= 0 || rp_total >= RP_MAX_POINTS) return;
    if (!rp_base) rp_base = t_unix - 4 * 3600;
    rp_id *r = rp_get(addr, hex);
    if (!r) return;
    if (flight && flight[0]) scpy(r->flight, flight, sizeof(r->flight));
    if (type && type[0] && !r->type[0]) scpy(r->type, type, sizeof(r->type));
    float t = (float)(t_unix - rp_base);
    if (flight && flight[0]) rp_callsign(r, t, flight);
    u32 k = r->n;   /* insert before k */
    if (r->n && t < r->p[r->n - 1].t) {
        u32 lo = 0, hi = r->n;
        while (lo < hi) { u32 m = (lo + hi) / 2; if (r->p[m].t <= t) lo = m + 1; else hi = m; }
        k = lo;
    }
    if (k > 0 && t - r->p[k - 1].t < RP_GAP) return;
    if (k < r->n && r->p[k].t - t < RP_GAP) return;
    if (r->n == r->cap) {
        u32 nc = r->cap ? r->cap * 2 : 64;
        rp_pt *np = xmalloc(nc * sizeof(rp_pt));
        if (!np) return;
        if (r->p) { copy_bytes(np, r->p, r->n * sizeof(rp_pt)); xfree(r->p); }
        r->p = np; r->cap = nc;
    }
    if (k < r->n) __builtin_memmove(r->p + k + 1, r->p + k, (r->n - k) * sizeof(rp_pt));
    r->p[k].t = t; r->p[k].mx = (float)merc_x(lon); r->p[k].my = (float)merc_y(lat); r->p[k].alt = alt;
    r->n++; rp_total++;
    if (rp_page && k < r->proc) { r->proc = k; r->fin_on = r->ga_on = 0; }   /* an older stretch: look it over for arrivals and departures too */
}

/* forget every position (the board page moves to another day) */
static void rp_clear(void) {
    for (int i = 0; i < rp_nid; i++) if (rp_ids[i].p) xfree(rp_ids[i].p);
    if (rp_ids) zero_bytes(rp_ids, RP_IDS * sizeof(rp_id));
    zero_bytes(rp_ihash, sizeof(rp_ihash));
    rp_nid = 0; rp_total = 0;
}

/* drop points older than t_unix */
static void rp_prune(double t_unix) {
    float t = (float)(t_unix - rp_base);
    for (int i = 0; i < rp_nid; i++) {
        rp_id *r = &rp_ids[i];
        u32 k = 0;
        while (k < r->n && r->p[k].t < t) k++;
        if (!k) continue;
        __builtin_memmove(r->p, r->p + k, (r->n - k) * sizeof(rp_pt));
        r->n -= k; rp_total -= k;
        r->proc = r->proc > k ? r->proc - k : 0;
    }
}

/* oldest and newest times held (unix s) */
static void rp_range(double *t0, double *t1) {
    double a = 0, b = 0;
    for (int i = 0; i < rp_nid; i++) {
        rp_id *r = &rp_ids[i];
        if (!r->n) continue;
        double s = rp_base + r->p[0].t, e = rp_base + r->p[r->n - 1].t;
        if (!a || s < a) a = s;
        if (e > b) b = e;
    }
    *t0 = a; *t1 = b;
}

/* ---- the replay view ------------------------------------------------------ */
static int rp_on, rp_playing, rp_speed_i = 2;
static const int rp_speeds[] = { 1, 5, 15, 30, 60, 120 };
static double rp_t, rp_tick_ms;        /* time shown (unix s) */
static ac_t *rp_acs;
static s32 rp_hash[MAX_AC * 2];
static int rp_n;
static float *rp_trail;                /* the selected aircraft's trail up to rp_t */
static ac_t *saved_acs;
static int saved_nac, rp_swapped;

static void view_begin(void) {
    if (!rp_on || !rp_acs || rp_swapped) return;
    saved_acs = acs; saved_nac = nac;
    acs = rp_acs; nac = rp_n; ac_hash = rp_hash;
    rp_swapped = 1;
}
static void view_end(void) {
    if (!rp_swapped) return;
    acs = saved_acs; nac = saved_nac; ac_hash = ac_hash_live;
    rp_swapped = 0;
}

static void rp_build(double now) {
    if (!rp_acs) {
        rp_acs = xcalloc(MAX_AC * sizeof(ac_t));
        rp_trail = xmalloc(TRAIL * 3 * sizeof(float));
        if (!rp_acs || !rp_trail) return;
    }
    float T = (float)(rp_t - rp_base);
    int db_budget = 24;
    rp_n = 0;
    for (int i = 0; i < rp_nid && rp_n < MAX_AC; i++) {
        rp_id *r = &rp_ids[i];
        if (!r->n || T < r->p[0].t - 1 || T > r->p[r->n - 1].t + 20) continue;
        u32 lo = 0, hi = r->n;   /* first point after T */
        while (lo < hi) { u32 m = (lo + hi) / 2; if (r->p[m].t <= T) lo = m + 1; else hi = m; }
        if (!lo) continue;
        const rp_pt *a = &r->p[lo - 1], *b = lo < r->n ? &r->p[lo] : 0, *pa = a, *pb = 0;
        double mx = a->mx, my = a->my; float alt = a->alt;
        if (b && b->t - a->t < 120) {
            float f = (T - a->t) / (b->t - a->t);
            mx += (b->mx - a->mx) * f; my += (b->my - a->my) * f;
            alt = a->alt < 0 || b->alt < 0 ? (f < 0.5f ? a->alt : b->alt) : a->alt + (b->alt - a->alt) * f;
            pb = b;
        } else {
            if (T - a->t > 20) continue;
            if (lo >= 2 && a->t - r->p[lo - 2].t < 120) { pa = &r->p[lo - 2]; pb = a; }
        }
        ac_t *o = &rp_acs[rp_n++];
        zero_bytes(o, sizeof(*o));
        o->addr = r->addr;
        scpy(o->hex, r->hex, sizeof(o->hex));
        scpy(o->flight, rp_flight_at(r, T), sizeof(o->flight));
        const ac_t *l = ac_find(r->addr);   /* still the live table here */
        if (l && l->db_state == DB_DONE) {
            scpy(o->reg, l->reg, sizeof(o->reg)); scpy(o->type, l->type, sizeof(o->type));
            scpy(o->type_long, l->type_long, sizeof(o->type_long)); scpy(o->cat, l->cat, sizeof(o->cat));
            scpy(o->src, l->src, sizeof(o->src));
            o->shape = l->shape; o->shape_scale = l->shape_scale; o->military = l->military; o->tisb = l->tisb; o->mlat = l->mlat;
        } else {
            if (r->db_state != DB_DONE && db_budget > 0) {   /* look it up as for a live aircraft */
                db_budget--;
                o->db_state = r->db_state == DB_WAIT ? DB_NEW : r->db_state; o->db_level = r->db_level;
                scpy(o->type, r->type, sizeof(o->type));
                db_resolve(o);
                r->db_state = o->db_state; r->db_level = o->db_level;
                if (o->db_state == DB_DONE) {
                    scpy(r->reg, o->reg, sizeof(r->reg)); scpy(r->type, o->type, sizeof(r->type)); scpy(r->type_long, o->type_long, sizeof(r->type_long));
                    r->military = o->military; r->shape = o->shape; r->shape_scale = o->shape_scale; r->shaped = 1;
                }
            }
            scpy(o->reg, r->reg, sizeof(o->reg)); scpy(o->type, r->type, sizeof(o->type)); scpy(o->type_long, r->type_long, sizeof(o->type_long));
            o->military = r->military;
            o->shape = r->shaped ? r->shape : ICON_UNKNOWN; o->shape_scale = r->shaped ? r->shape_scale : 1;
        }
        o->mx = mx; o->my = my; o->lat = merc_lat(my); o->lon = merc_lon(mx);
        o->has_pos = 1; o->pos_ms = o->seen_ms = o->present_ms = now;
        o->ground = alt == -1; o->has_alt = alt != -2; o->alt = alt < 0 ? 0 : alt;
        if (pb && pb->t > pa->t) {
            double dx = pb->mx - pa->mx, dy = pb->my - pa->my;
            if (dx != 0 || dy != 0) {
                double trk = atan2_(dx, -dy) * 180 / PI;
                o->track = (float)(trk < 0 ? trk + 360 : trk); o->has_track = 1;
            }
            double nm = gc_dist_nm(merc_lat(pa->my), merc_lon(pa->mx), merc_lat(pb->my), merc_lon(pb->mx));
            o->gs = (float)(nm / ((pb->t - pa->t) / 3600.0)); o->has_gs = o->gs < 2000;
        }
        o->db_state = DB_DONE;
        if (o->addr == selected_addr && rp_trail) {   /* trail up to now in the replay */
            u32 from = lo > TRAIL ? lo - TRAIL : 0, n = 0;
            o->tx = rp_trail; o->ty = rp_trail + TRAIL; o->talt = rp_trail + 2 * TRAIL;
            for (u32 k = from; k < lo && T - r->p[k].t < 3 * 3600; k++, n++) { o->tx[n] = r->p[k].mx; o->ty[n] = r->p[k].my; o->talt[n] = r->p[k].alt; }
            o->tn = (u16)n; o->thead = (u16)(n % TRAIL);
        }
    }
    view_begin();   /* index the replay table */
    ac_rehash();
    view_end();
}

static void rp_toggle(double now) {
    double t0, t1;
    rp_range(&t0, &t1);
    if (!rp_on && t1 - t0 < 60) return;   /* nothing to replay yet */
    rp_on = !rp_on;
    rp_playing = 0;
    if (rp_on) { rp_t = MAX(t0, t1 - 15 * 60); rp_tick_ms = now; }
}

/* advance the replay clock; at the newest point it stops */
static void rp_tick(double now) {
    if (!rp_on) return;
    if (rp_playing) {
        double t0, t1;
        rp_range(&t0, &t1);
        rp_t += (now - rp_tick_ms) / 1000 * rp_speeds[rp_speed_i];
        if (rp_t >= t1) { rp_t = t1; rp_playing = 0; }
    }
    rp_tick_ms = now;
}

/* ---- statistics series: aircraft count and message rate --------------------- */
#define ST_N 1024
static double st_t[ST_N];
static float st_ac[ST_N], st_rate[ST_N];   /* rate -1: not known (from the history) */
static int st_n;
static void st_put(double t, float ac, float rate) {
    int k = st_n;
    while (k > 0 && st_t[k - 1] > t) k--;
    if (rate >= 0) {   /* a live sample takes over a history one (count only) close to it */
        for (int i = MAX(0, k - 1); i < MIN(st_n, k + 1); i++)
            if (st_rate[i] < 0 && fabs_(st_t[i] - t) < 25) { st_t[i] = t; st_ac[i] = ac; st_rate[i] = rate; return; }
    }
    if ((k > 0 && t - st_t[k - 1] < 25) || (k < st_n && st_t[k] - t < 25)) return;
    if (st_n == ST_N) {   /* drop the oldest */
        for (int i = 1; i < ST_N; i++) { st_t[i - 1] = st_t[i]; st_ac[i - 1] = st_ac[i]; st_rate[i - 1] = st_rate[i]; }
        st_n--; if (k) k--;
    }
    for (int i = st_n; i > k; i--) { st_t[i] = st_t[i - 1]; st_ac[i] = st_ac[i - 1]; st_rate[i] = st_rate[i - 1]; }
    st_t[k] = t; st_ac[k] = ac; st_rate[k] = rate;
    st_n++;
}
