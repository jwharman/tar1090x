/* Flight routes (origin - destination) for callsigns, from the same route API
 * the classic map uses (config.js routeApiUrl, by default adsb.im routeset).
 * Callsigns are collected and sent in one POST at most every 30 s, as that
 * API asks: {"planes":[{"callsign":..,"lat":..,"lng":..}, ...]}. The answer
 * is a list of {"callsign":..,"_airports":[{"icao":..,"iata":..}, ...]}.
 * Results are kept for 6 hours, unknown callsigns are asked again after 30 min.
 */

static char routes_url[128];    /* config routes=; empty: no lookups */
static int routes_on;           /* setting: off unless chosen (or the page's config turns it on) */
enum { RT_EMPTY, RT_TODO, RT_ASKED, RT_DONE };
typedef struct { char cs[10]; char route[40]; u8 state; double next_ms; } route_t;
#define ROUTES 2048
static route_t routes[ROUTES];
static double routes_last_post = -1e12;
static int routes_inflight;
static u32 routes_known;

static route_t *route_slot(const char *cs, int create) {
    u32 h = 2166136261u;
    for (const char *p = cs; *p; p++) h = (h ^ (u8)*p) * 16777619u;
    for (u32 k = 0; k < ROUTES; k++) {
        route_t *r = &routes[(h + k) & (ROUTES - 1)];
        if (r->state == RT_EMPTY) {
            if (!create) return 0;
            scpy(r->cs, cs, sizeof(r->cs));
            r->route[0] = 0; r->state = RT_TODO; r->next_ms = 0;
            return r;
        }
        if (seq(r->cs, cs)) return r;
    }
    return 0;   /* full: no more lookups this session */
}

static const char *swim_route(const char *cs);   /* swim.h: the FAA flight plan, when there is one */
static const char *route_of(const ac_t *a) {
    if (!a->flight[0]) return "";
    const char *fp = swim_route(a->flight);
    if (fp[0]) return fp;
    route_t *r = route_slot(a->flight, 0);
    return r && r->state == RT_DONE ? r->route : "";
}

static int route_wanted(const ac_t *a) {
    return a->flight[0] && a->has_pos && !seq(a->flight, a->reg) && !(a->addr & NONICAO);
}

/* every frame: queue new callsigns, send one batch every 30 s */
static void routes_pump(double now) {
    if (!routes_on || !routes_url[0]) return;
    for (int i = 0; i < nac; i++) {
        ac_t *a = &acs[i];
        if (!route_wanted(a)) continue;
        route_t *r = route_slot(a->flight, 1);
        if (r && r->state == RT_DONE && now >= r->next_ms) r->state = RT_TODO;
    }
    if (routes_inflight || now - routes_last_post < 30000) return;
    static char body[100 * 64 + 32];
    sb_t b; sb_init(&b, body, sizeof(body));
    sb_s(&b, "{\"planes\":[");
    int n = 0;
    for (int i = 0; i < nac && n < 100; i++) {
        ac_t *a = &acs[i];
        if (!route_wanted(a)) continue;
        route_t *r = route_slot(a->flight, 0);
        if (!r || r->state != RT_TODO) continue;
        if (n) sb_c(&b, ',');
        sb_s(&b, "{\"callsign\":\""); sb_s(&b, a->flight); sb_s(&b, "\",\"lat\":"); sb_f(&b, a->lat, 4);
        sb_s(&b, ",\"lng\":"); sb_f(&b, a->lon, 4); sb_c(&b, '}');
        r->state = RT_ASKED;
        n++;
    }
    sb_s(&b, "]}");
    if (!n) return;
    routes_inflight = 1;
    routes_last_post = now;
    js_post(F_ROUTES << 24, routes_url, slen(routes_url), body, b.n);
}

static void routes_fetched(char *buf, u32 len, int ok, double now) {
    routes_inflight = 0;
    if (ok) {
        js_t j; int f = 1;
        js_init(&j, buf, len);
        if (js_eat(&j, '[')) {
            while (js_elem(&j, &f)) {
                if (!js_eat(&j, '{')) { js_skip(&j); continue; }
                char key[16], cs[12] = "", rs[40] = "", ap[8];
                int f2 = 1;
                while (js_member(&j, &f2, key, sizeof(key))) {
                    if (seq(key, "callsign") && js_peek(&j) == '"') js_str(&j, cs, sizeof(cs));
                    else if (seq(key, "_airports") && js_peek(&j) == '[') {
                        sb_t b; sb_init(&b, rs, sizeof(rs));
                        int f3 = 1;
                        j.p++;
                        while (js_elem(&j, &f3)) {
                            if (!js_eat(&j, '{')) { js_skip(&j); continue; }
                            int f4 = 1; char k4[12]; ap[0] = 0;
                            while (js_member(&j, &f4, k4, sizeof(k4))) {
                                if (seq(k4, "icao") && js_peek(&j) == '"') js_str(&j, ap, sizeof(ap));
                                else if (seq(k4, "iata") && js_peek(&j) == '"' && !ap[0]) js_str(&j, ap, sizeof(ap));
                                else js_skip(&j);
                            }
                            if (ap[0]) { if (b.n) sb_s(&b, " - "); sb_s(&b, ap); }
                        }
                    } else js_skip(&j);
                }
                trim_right(cs);
                route_t *r = cs[0] ? route_slot(cs, 0) : 0;
                if (r) { scpy(r->route, rs, sizeof(r->route)); r->state = RT_DONE; r->next_ms = now + (rs[0] ? 6 * 3600e3 : 1800e3); if (rs[0]) routes_known++; }
            }
        }
    }
    /* anything asked but not answered: done for now (or asked again later if the request failed) */
    for (int i = 0; i < ROUTES; i++)
        if (routes[i].state == RT_ASKED) {
            if (ok) { routes[i].state = RT_DONE; routes[i].next_ms = now + 1800e3; }
            else routes[i].state = RT_TODO;
        }
    xfree(buf);
}
