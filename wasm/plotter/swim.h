/* FAA SWIM data from the tar1090x-extras service (extras/README.md), as
 * extras/flights.json:
 *
 *   {"t": <unix s>, "src": "FAA SWIM",
 *    "flights": [[callsign, hex, type, from, to, dep_t, dep_actual, arr_t, arr_actual, dep_rwy, arr_rwy, diverted_from], ...],
 *    "events":  [[airport, "A" or "D", callsign, hex, type, runway, t, other_airport, source], ...]}
 *
 * Flights are the FAA's flight plans (SFDPS), and are the authority for the
 * route shown (origin - destination) ahead of the route API. Events are
 * arrivals and departures the FAA reported (tower departure events, surface
 * movement, actual times in flight plans); they go on the Airports board,
 * merged with the ones found in the positions, and their runway wins. A
 * flight whose destination changed in the air (diverted_from is its first
 * destination) gets an orange ring and "diverted from" in its route.
 * Without the service the file is a 404 and nothing changes. */

typedef struct { char cs[9], type[6], from[5], to[5], div[5], route[40]; u32 hex; u8 used; } swf_t;
#define SWF_N 4096
static swf_t swf[SWF_N];
static int swf_count, swim_state;   /* swim_state: 0 not asked, 1 asked, 2 have it, 3 none */
static double swim_ms, swim_t;
static int swim_early;   /* loaded before the airports were: load again once they are */

static u32 swf_hash(const char *cs) { u32 h = 2166136261u; for (; *cs; cs++) h = (h ^ (u8)*cs) * 16777619u; return h; }
static swf_t *swf_find(const char *cs, int create) {
    if (!cs[0]) return 0;
    u32 h = swf_hash(cs);
    for (u32 k = 0; k < SWF_N / 2; k++) {
        swf_t *f = &swf[(h + k) & (SWF_N - 1)];
        if (!f->used) { if (!create) return 0; zero_bytes(f, sizeof(*f)); scpy(f->cs, cs, sizeof(f->cs)); f->used = 1; swf_count++; return f; }
        if (seq(f->cs, cs)) return f;
    }
    return 0;
}

/* the route from the FAA flight plan, "KOKC - KDEN" (routes.h asks this first) */
static const char *swim_route(const char *cs) {
    const swf_t *f = swf_count ? swf_find(cs, 0) : 0;
    return f && f->route[0] ? f->route : "";
}

/* diverting: the FAA gave this flight a new destination while it was in the air */
static const char *swim_diverted(const ac_t *a) {
    const swf_t *f = swf_count && a->flight[0] ? swf_find(a->flight, 0) : 0;
    return f && f->div[0] ? f->div : 0;
}

/* the runway end at an airport by its name ("17C", or "17C/35C" from surface movement) */
static int swim_runway(u32 ai, const char *name, u16 *rwy, u8 *end) {
    const airport_t *a = &airports[ai];
    char n[6]; int m = 0;
    while (name[m] && name[m] != '/' && m < 5) { n[m] = name[m]; m++; }
    n[m] = 0;
    if (!n[0]) return 0;
    char alt[6]; sb_t b; sb_init(&b, alt, sizeof(alt));   /* "9" and "09" are the same runway */
    if (n[0] == '0') sb_s(&b, n + 1); else { sb_c(&b, '0'); sb_s(&b, n); }
    for (u32 w = 0; w < a->nr; w++) {
        const rwy_t *r = &rwys[ap_rwys[a->r0 + w]];
        for (int e = 0; e < 2; e++) {
            const char *id = e ? r->e2 : r->e1;
            if (seq(id, n) || seq(id, alt)) { *rwy = (u16)ap_rwys[a->r0 + w]; *end = (u8)e; return 1; }
        }
    }
    return 0;
}

/* an FAA-reported arrival or departure: merged with one found in the positions
 * (same aircraft, airport and kind within 15 minutes), else added */
static void swim_event(u32 ai, int kind, const char *cs, u32 hex, const char *type, const char *rwy_name, double t) {
    u16 rwy = 0xffff; u8 end = 0;
    int have_rwy = rwy_name[0] && swim_runway(ai, rwy_name, &rwy, &end);
    for (int i = 0; i < apev_n; i++) {
        apev_t *e = &apevs[i];
        if (e->ap != ai || e->kind != kind || fabs_(e->t - t) > 900) continue;
        if (!((hex && e->addr == hex) || (cs[0] && seq(e->flight, cs)))) continue;
        if (!e->src) e->t = t;                     /* the FAA's time over the one estimated here */
        if (have_rwy) { e->rwy = rwy; e->end = end; }
        if (!e->addr && hex) e->addr = hex;
        if (!e->type[0] && type[0]) scpy(e->type, type, sizeof(e->type));
        e->src = 1;
        return;
    }
    /* one the page found at another airport for the same aircraft is a wrong guess: hide it */
    for (int i = 0; i < apev_n; i++) {
        apev_t *g = &apevs[i];
        if (!g->src && g->ap != ai && g->kind == kind && fabs_(g->t - t) < 900 && ((hex && g->addr == hex) || (cs[0] && seq(g->flight, cs)))) g->t = -1e18;
    }
    apev_t *e = &apevs[apev_head];
    zero_bytes(e, sizeof(*e));
    e->addr = hex; scpy(e->flight, cs[0] ? cs : "?", sizeof(e->flight)); scpy(e->type, type, sizeof(e->type));
    e->ap = (u16)ai; e->rwy = rwy; e->end = end; e->kind = (u8)kind; e->t = t; e->src = 1;
    apev_head = (apev_head + 1) % APEV_N;
    if (apev_n < APEV_N) apev_n++;
}

/* is this airport one the board covers (within about 300 nm of the receiver)? */
static int swim_near(int ai) {
    if (ai < 0 || !ap_ready) return 0;
    const airport_t *a = &airports[ai];
    return fabs_(a->lat - rx_lat) <= 5.2 && fabs_(a->lon - rx_lon) <= 5.2 / MAX(0.2, cos_(rx_lat * PI / 180));
}

static void swim_loaded(const char *buf, u32 len) {
    js_t j; char key[16]; int f1 = 1;
    js_init(&j, buf, len);
    if (!js_eat(&j, '{')) { swim_state = 3; return; }
    zero_bytes(swf, sizeof(swf)); swf_count = 0;
    while (js_member(&j, &f1, key, sizeof(key))) {
        if (seq(key, "t") && js_peek(&j) != 'n') { swim_t = js_num(&j); continue; }
        int flights = seq(key, "flights"), events = seq(key, "events");
        if ((!flights && !events) || !js_eat(&j, '[')) { js_skip(&j); continue; }
        int f2 = 1;
        while (js_elem(&j, &f2)) {
            if (!js_eat(&j, '[')) { js_skip(&j); continue; }
            char s[6][12]; double num[4] = { 0 }; int ns = 0, nn = 0, f3 = 1;
            zero_bytes(s, sizeof(s));
            /* flights: 5 strings, 4 numbers, 2 strings; events: 6 strings, 1 number, 2 strings */
            int idx = 0;
            char tail[3][12]; zero_bytes(tail, sizeof(tail)); int nt = 0;
            while (js_elem(&j, &f3)) {
                char c = js_peek(&j);
                int str_slots = flights ? 5 : 6, num_slots = flights ? 4 : 1;
                if (idx < str_slots) { if (c == '"') js_str(&j, s[ns], sizeof(s[0])); else js_skip(&j); ns++; }
                else if (idx < str_slots + num_slots) { if (c != 'n' && c != '"') num[nn] = js_num(&j); else js_skip(&j); nn++; }
                else if (nt < 3) { if (c == '"') js_str(&j, tail[nt], sizeof(tail[0])); else js_skip(&j); nt++; }
                else js_skip(&j);
                idx++;
            }
            int non;
            if (flights) {
                swf_t *f = swf_find(s[0], 1);
                if (!f) continue;
                f->hex = s[1][0] ? parse_hex(s[1], &non) : 0;
                scpy(f->type, s[2], sizeof(f->type)); scpy(f->from, s[3], sizeof(f->from)); scpy(f->to, s[4], sizeof(f->to));
                sb_t b; sb_init(&b, f->route, sizeof(f->route));
                scpy(f->div, tail[2], sizeof(f->div));
                if (f->from[0] && f->to[0]) { sb_s(&b, f->from); sb_s(&b, " - "); sb_s(&b, f->to); }
                if (f->route[0] && f->div[0]) { sb_s(&b, " (diverted from "); sb_s(&b, f->div); sb_c(&b, ')'); }
                /* flight-plan actual times at airports the board covers */
                if (ap_ready) {
                    int da = airport_by_id(f->from), aa = airport_by_id(f->to);
                    if (num[1] > 0 && num[0] > 0 && swim_near(da)) swim_event((u32)da, 2, f->cs, f->hex, f->type, tail[0], num[0]);
                    if (num[3] > 0 && num[2] > 0 && swim_near(aa)) swim_event((u32)aa, 1, f->cs, f->hex, f->type, tail[1], num[2]);
                }
            } else if (ap_ready) {
                int ai = airport_by_id(s[0]);
                if (!swim_near(ai) || num[0] <= 0) continue;
                u32 hex = s[3][0] ? parse_hex(s[3], &non) : 0;
                swim_event((u32)ai, s[1][0] == 'A' ? 1 : 2, s[2], hex, s[4], s[5], num[0]);
            }
        }
    }
    swim_state = 2;
    swim_early = !ap_ready;
}
