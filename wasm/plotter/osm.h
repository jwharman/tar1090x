/* OpenStreetMap detail from vector tiles.
 *
 * Tiles are Mapbox Vector Tiles in the OpenMapTiles schema (OpenFreeMap's
 * planet build, zoom 0-14), fetched from the page's own server as
 * <osm_url>/{z}/{x}/{y}.pbf (see osm-cache/). The browser undoes the gzip
 * transfer encoding, so this file only reads protobuf. Each tile is decoded
 * once into compact arrays (16-bit tile coordinates, class codes, ASCII names)
 * and kept in an LRU cache; drawing clips every tile to its own square so
 * road casings and fills line up across tile edges. Missing tiles are covered
 * by a loaded ancestor (overzoomed) or, failing that, the Natural Earth map.
 */

#define OSM_MAXZ 14
#define OSM_SLOTS 192
#define OSM_INFLIGHT 6
#define OSM_MEM_CAP (80u << 20)
#define OSM_MIN_VIEWZ 6.0
#define OSM_EXTENT 4096

static char osm_url[128];        /* empty: OSM detail off */
static int osm_inflight, osm_dirty, osm_used;
static u32 osm_epoch, osm_mem;
static double osm_dirty_ms;

/* ---- layers and classes ---------------------------------------------------- */
enum { OL_NONE, OL_WATER, OL_WATERWAY, OL_LANDCOVER, OL_LANDUSE, OL_PARK, OL_ROAD, OL_ROADNAME,
       OL_PLACE, OL_BUILDING, OL_AEROWAY, OL_WATERNAME };

enum { K_OTHER,
       K_MOTORWAY, K_TRUNK, K_PRIMARY, K_SECONDARY, K_TERTIARY, K_MINOR, K_SERVICE, K_TRACK, K_PATH,
       K_RAIL, K_TRANSIT,
       K_RIVER, K_STREAM, K_CANAL,
       K_WOOD, K_GRASS, K_WETLAND, K_ICE, K_SAND, K_ROCK,
       K_RESIDENTIAL, K_COMMERCIAL, K_INDUSTRIAL, K_CEMETERY, K_HOSPITAL, K_SCHOOL, K_MILITARY, K_PITCH,
       K_RUNWAY, K_TAXIWAY, K_APRON, K_AERODROME,
       K_COUNTRY, K_STATE, K_CITY, K_TOWN, K_VILLAGE, K_SUBURB, K_HAMLET, K_NEIGHBOURHOOD, K_ISLAND,
       K_OCEAN, K_SEA, K_LAKE };

static const struct { const char *s; u8 k; } kmap[] = {
    { "motorway", K_MOTORWAY }, { "trunk", K_TRUNK }, { "primary", K_PRIMARY }, { "secondary", K_SECONDARY },
    { "tertiary", K_TERTIARY }, { "minor", K_MINOR }, { "service", K_SERVICE }, { "track", K_TRACK },
    { "path", K_PATH }, { "rail", K_RAIL }, { "transit", K_TRANSIT },
    { "river", K_RIVER }, { "stream", K_STREAM }, { "drain", K_STREAM }, { "ditch", K_STREAM }, { "canal", K_CANAL },
    { "wood", K_WOOD }, { "forest", K_WOOD }, { "grass", K_GRASS }, { "wetland", K_WETLAND }, { "ice", K_ICE },
    { "glacier", K_ICE }, { "sand", K_SAND }, { "beach", K_SAND }, { "rock", K_ROCK },
    { "residential", K_RESIDENTIAL }, { "commercial", K_COMMERCIAL }, { "retail", K_COMMERCIAL },
    { "industrial", K_INDUSTRIAL }, { "railway", K_INDUSTRIAL }, { "cemetery", K_CEMETERY },
    { "hospital", K_HOSPITAL }, { "school", K_SCHOOL }, { "university", K_SCHOOL }, { "college", K_SCHOOL },
    { "kindergarten", K_SCHOOL }, { "military", K_MILITARY }, { "pitch", K_PITCH }, { "stadium", K_PITCH },
    { "playground", K_PITCH },
    { "runway", K_RUNWAY }, { "taxiway", K_TAXIWAY }, { "apron", K_APRON }, { "aerodrome", K_AERODROME },
    { "heliport", K_AERODROME },
    { "country", K_COUNTRY }, { "state", K_STATE }, { "province", K_STATE }, { "city", K_CITY },
    { "town", K_TOWN }, { "village", K_VILLAGE }, { "suburb", K_SUBURB }, { "quarter", K_SUBURB },
    { "hamlet", K_HAMLET }, { "neighbourhood", K_NEIGHBOURHOOD }, { "island", K_ISLAND },
    { "ocean", K_OCEAN }, { "sea", K_SEA }, { "bay", K_SEA }, { "strait", K_SEA }, { "lake", K_LAKE },
    { "reservoir", K_LAKE }, { "pond", K_LAKE },
};

static int bytes_eq(const u8 *p, u32 n, const char *s) {
    for (u32 i = 0; i < n; i++) if (!s[i] || (u8)s[i] != p[i]) return 0;
    return s[n] == 0;
}

static u8 class_code(const u8 *p, u32 n) {
    for (u32 i = 0; i < sizeof(kmap) / sizeof(kmap[0]); i++) if (bytes_eq(p, n, kmap[i].s)) return kmap[i].k;
    return K_OTHER;
}

static u8 layer_code(const u8 *p, u32 n) {
    static const struct { const char *s; u8 l; } m[] = {
        { "water", OL_WATER }, { "waterway", OL_WATERWAY }, { "landcover", OL_LANDCOVER },
        { "landuse", OL_LANDUSE }, { "park", OL_PARK }, { "transportation", OL_ROAD },
        { "transportation_name", OL_ROADNAME }, { "place", OL_PLACE }, { "building", OL_BUILDING },
        { "aeroway", OL_AEROWAY }, { "water_name", OL_WATERNAME },
    };
    for (u32 i = 0; i < sizeof(m) / sizeof(m[0]); i++) if (bytes_eq(p, n, m[i].s)) return m[i].l;
    return OL_NONE;
}

/* ---- names: UTF-8 to the font's ASCII, folding Latin accents ------------- */
static const char latin1_fold[] = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYTsaaaaaaaceeeeiiiidnooooo/ouuuuyty";
static const char latinA_fold[] =
    "AaAaAaCcCcCcCcDdDdEeEeEeEeEeGgGgGgGgHhHhIiIiIiIiIiJjJjKkkLlLlLlLlLlNnNnNnnNnOoOoOoRrRrRrSsSsSsSsTtTtTtUuUuUuUuUuUuWwYyYZzZzZzs";

/* returns the ASCII length, or 0 when the name uses other scripts */
static u32 name_ascii(const u8 *s, u32 n, char *out, u32 cap) {
    u32 o = 0;
    for (u32 i = 0; i < n && o + 1 < cap;) {
        u32 c = s[i];
        if (c < 0x80) { i++; }
        else if ((c & 0xe0) == 0xc0 && i + 1 < n) { c = ((c & 0x1f) << 6) | (s[i + 1] & 0x3f); i += 2; }
        else if ((c & 0xf0) == 0xe0 && i + 2 < n) { c = ((c & 0x0f) << 12) | ((s[i + 1] & 0x3f) << 6) | (s[i + 2] & 0x3f); i += 3; }
        else return 0;
        char a;
        if (c >= 32 && c < 127) a = (char)c;
        else if (c >= 0xc0 && c <= 0xff) a = latin1_fold[c - 0xc0];
        else if (c >= 0x100 && c <= 0x17f) a = latinA_fold[c - 0x100];
        else if (c == 0x2019 || c == 0x2018) a = '\'';
        else if (c == 0x2013 || c == 0x2014) a = '-';
        else return 0;
        out[o++] = a;
    }
    out[o] = 0;
    return o;
}

/* ---- decoded tiles --------------------------------------------------------- */
typedef struct { u8 layer, cls, flags, gtype; u16 rank, nring; u32 ring0, name; } of_t;   /* name: offset + 1 */
typedef struct { u32 pt0, n; } or_t;
enum { OF_TUNNEL = 1, OF_BRIDGE = 2, OF_CAPITAL = 4 };

typedef struct {
    s8 state;            /* 0 free, 1 loading, 2 ready, 3 failed */
    u8 z;
    u32 x, y, used;
    double retry_ms;
    of_t *f; or_t *r; s16 *p; char *names;
    u32 nf, nr, np, nn, bytes;
} otile_t;

static otile_t otiles[OSM_SLOTS];

static void otile_clear(otile_t *t) {
    xfree(t->f); xfree(t->r); xfree(t->p); xfree(t->names);
    osm_mem -= t->bytes;
    t->f = 0; t->r = 0; t->p = 0; t->names = 0;
    t->nf = t->nr = t->np = t->nn = t->bytes = 0;
}

static otile_t *otile_find(int z, u32 x, u32 y) {
    for (int i = 0; i < OSM_SLOTS; i++) {
        otile_t *t = &otiles[i];
        if (t->state && t->z == z && t->x == x && t->y == y) return t;
    }
    return 0;
}

/* ---- protobuf ---------------------------------------------------------------- */
static u64 pb_var(const u8 **p, const u8 *e) {
    u64 v = 0;
    for (int s = 0; *p < e && s < 64; s += 7) {
        u8 b = *(*p)++;
        v |= (u64)(b & 0x7f) << s;
        if (!(b & 0x80)) return v;
    }
    *p = e;   /* truncated: stop the caller */
    return v;
}

static int pb_skip(const u8 **p, const u8 *e, u32 wt) {
    switch (wt) {
    case 0: pb_var(p, e); return 1;
    case 1: if (e - *p < 8) return 0; *p += 8; return 1;
    case 2: { u64 n = pb_var(p, e); if ((u64)(e - *p) < n) return 0; *p += n; return 1; }
    case 5: if (e - *p < 4) return 0; *p += 4; return 1;
    }
    return 0;
}

/* length-delimited field: returns its end, or 0 when malformed */
static const u8 *pb_sub(const u8 **p, const u8 *e) {
    u64 n = pb_var(p, e);
    if ((u64)(e - *p) < n) return 0;
    const u8 *s = *p;
    *p += n;
    return s + n;
}

/* Value message: string, or a number of any of the numeric kinds */
static int pb_value(const u8 *v, const u8 *ve, const u8 **str, u32 *slen_, double *num) {
    *str = 0; *slen_ = 0; *num = 0;
    while (v < ve) {
        u64 key = pb_var(&v, ve);
        u32 f = (u32)(key >> 3), wt = key & 7;
        if (f == 1 && wt == 2) { u64 n = pb_var(&v, ve); if ((u64)(ve - v) < n) return 0; *str = v; *slen_ = (u32)n; v += n; }
        else if (wt == 2) { if (!pb_sub(&v, ve)) return 0; }
        else if (f == 2 && wt == 5 && ve - v >= 4) { float x; copy_bytes(&x, v, 4); *num = x; v += 4; }
        else if (f == 3 && wt == 1 && ve - v >= 8) { double x; copy_bytes(&x, v, 8); *num = x; v += 8; }
        else if ((f == 4 || f == 5) && wt == 0) *num = (double)(s64)pb_var(&v, ve);
        else if (f == 6 && wt == 0) { u64 x = pb_var(&v, ve); *num = (double)((s64)(x >> 1) ^ -(s64)(x & 1)); }
        else if (f == 7 && wt == 0) *num = (double)pb_var(&v, ve);
        else if (!pb_skip(&v, ve, wt)) return 0;
    }
    return 1;
}

/* ---- tile decoding ------------------------------------------------------------ */
/* scratch arrays reused for every tile; the result is copied out at exact size */
static of_t *sf; static u32 sf_cap, sf_n;
static or_t *sr; static u32 sr_cap, sr_n;
static s16 *sp; static u32 sp_cap, sp_n;     /* sp_n counts points (2 values each) */
static char *sn; static u32 sn_cap, sn_n;
static u8 *lk; static u32 lk_cap;            /* per-layer key codes */
static const u8 **lv; static u32 lv_cap;     /* per-layer values: start, end pairs */
static u8 *lvc; static u32 lvc_cap;          /* class code per value, 255 = not yet looked up */

static void *grow(void *p, u32 *cap, u32 need, u32 el) {
    if (need <= *cap) return p;
    u32 nc = MAX(need, *cap * 2 + 1024);
    void *q = xmalloc(nc * el);
    if (!q) return 0;
    if (p) { copy_bytes(q, p, *cap * el); xfree(p); }
    *cap = nc;
    return q;
}
#define GROW(arr, cap, need) do { void *q_ = grow((void *)(arr), &(cap), (need), sizeof(*(arr))); if (!q_) return 0; (arr) = q_; } while (0)

enum { KY_OTHER, KY_CLASS, KY_NAME, KY_NAME_INT, KY_NAME_EN, KY_NAME_LATIN, KY_REF, KY_BRUNNEL, KY_RANK, KY_CAPITAL };

static u8 key_code(const u8 *p, u32 n) {
    if (bytes_eq(p, n, "class")) return KY_CLASS;
    if (bytes_eq(p, n, "name")) return KY_NAME;
    if (bytes_eq(p, n, "name_int")) return KY_NAME_INT;
    if (bytes_eq(p, n, "name_en") || bytes_eq(p, n, "name:en")) return KY_NAME_EN;
    if (bytes_eq(p, n, "name:latin")) return KY_NAME_LATIN;
    if (bytes_eq(p, n, "ref")) return KY_REF;
    if (bytes_eq(p, n, "brunnel")) return KY_BRUNNEL;
    if (bytes_eq(p, n, "rank")) return KY_RANK;
    if (bytes_eq(p, n, "capital")) return KY_CAPITAL;
    return KY_OTHER;
}

static s16 clamp16(double v) { return (s16)(v < -32000 ? -32000 : v > 32000 ? 32000 : v); }

/* length-delimited field: sets [*s, *se) and advances, 0 when malformed */
static int pb_bytes(const u8 **p, const u8 *e, const u8 **s, const u8 **se) {
    u64 n = pb_var(p, e);
    if ((u64)(e - *p) < n) return 0;
    *s = *p; *se = *p + n; *p += n;
    return 1;
}

static int decode_feature(const u8 *p, const u8 *e, u8 layer, u32 nk, u32 nv, double sc) {
    const u8 *tg = 0, *tge = 0, *gm = 0, *gme = 0;
    u32 gtype = 0;
    while (p < e) {
        u64 key = pb_var(&p, e);
        u32 f = (u32)(key >> 3), wt = key & 7;
        if (f == 2 && wt == 2) { if (!pb_bytes(&p, e, &tg, &tge)) return 1; }
        else if (f == 3 && wt == 0) gtype = (u32)pb_var(&p, e);
        else if (f == 4 && wt == 2) { if (!pb_bytes(&p, e, &gm, &gme)) return 1; }
        else if (!pb_skip(&p, e, wt)) return 1;
    }
    if (!gm || gtype < 1 || gtype > 3) return 1;

    /* tags */
    u8 cls = K_OTHER, flags = 0;
    u32 rank = 0;
    const u8 *nm = 0; u32 nml = 0; int nmpri = -1;
    while (tg && tg < tge) {
        u32 ki = (u32)pb_var(&tg, tge), vi = (u32)pb_var(&tg, tge);
        if (ki >= nk || vi >= nv || lk[ki] == KY_OTHER) continue;
        const u8 *s; u32 sl; double num;
        if (!pb_value(lv[2 * vi], lv[2 * vi + 1], &s, &sl, &num)) continue;
        switch (lk[ki]) {
        case KY_CLASS:
            if (s) { if (lvc[vi] == 255) lvc[vi] = class_code(s, sl); cls = lvc[vi]; }
            break;
        case KY_NAME: case KY_NAME_INT: case KY_NAME_EN: case KY_NAME_LATIN: case KY_REF: {
            int pri = lk[ki] == KY_REF ? 0 : lk[ki] == KY_NAME ? 1 : lk[ki] == KY_NAME_EN ? 2 : lk[ki] == KY_NAME_INT ? 3 : 4;
            if (s && sl && pri > nmpri) { nm = s; nml = sl; nmpri = pri; }
            break;
        }
        case KY_BRUNNEL:
            if (s && bytes_eq(s, sl, "tunnel")) flags |= OF_TUNNEL;
            else if (s && bytes_eq(s, sl, "bridge")) flags |= OF_BRIDGE;
            break;
        case KY_RANK: rank = (u32)CLAMP(num, 0, 65535); break;
        case KY_CAPITAL: if (num == 2) flags |= OF_CAPITAL; break;
        }
    }

    /* what to keep */
    int keep = 0;
    switch (layer) {
    case OL_WATER: keep = gtype == 3; break;
    case OL_WATERWAY: keep = gtype == 2; if (cls != K_RIVER && cls != K_CANAL) cls = K_STREAM; break;
    case OL_LANDCOVER: keep = gtype == 3 && cls >= K_WOOD && cls <= K_ROCK; break;
    case OL_LANDUSE:
        if (cls == K_SUBURB) cls = K_RESIDENTIAL;
        keep = gtype == 3 && cls >= K_RESIDENTIAL && cls <= K_PITCH;
        break;
    case OL_PARK: keep = gtype == 3; break;
    case OL_ROAD: keep = gtype == 2 && cls >= K_MOTORWAY && cls <= K_TRANSIT; break;
    case OL_ROADNAME: keep = gtype == 2 && nm && cls >= K_MOTORWAY && cls <= K_SERVICE; break;
    case OL_PLACE: keep = gtype == 1 && nm && cls >= K_COUNTRY && cls <= K_ISLAND; break;
    case OL_BUILDING: keep = gtype == 3; break;
    case OL_AEROWAY: keep = gtype >= 2 && cls >= K_RUNWAY && cls <= K_AERODROME; break;
    case OL_WATERNAME: keep = gtype == 1 && nm; break;
    }
    if (!keep) return 1;

    u32 name = 0;
    if (nm && (layer == OL_ROADNAME || layer == OL_PLACE || layer == OL_WATERNAME || layer == OL_WATERWAY)) {
        char buf[64];
        u32 L = name_ascii(nm, nml, buf, sizeof(buf));
        if (L) {
            GROW(sn, sn_cap, sn_n + L + 1);
            copy_bytes(sn + sn_n, buf, L + 1);
            name = sn_n + 1;
            sn_n += L + 1;
        } else if (layer != OL_WATERWAY) return 1;   /* label in a script the font lacks */
    }

    /* geometry: MoveTo 1, LineTo 2, ClosePath 7 */
    u32 ring0 = sr_n, cmd = 0, cnt = 0;
    s32 cx = 0, cy = 0;
    const u8 *g = gm;
    while (g < gme) {
        if (!cnt) {
            u32 c = (u32)pb_var(&g, gme);
            cmd = c & 7; cnt = c >> 3;
            if (cmd == 7) { cnt = 0; continue; }
            if (cmd != 1 && cmd != 2) break;
            continue;
        }
        u32 a = (u32)pb_var(&g, gme), b = (u32)pb_var(&g, gme);
        cx += (s32)(a >> 1) ^ -(s32)(a & 1);
        cy += (s32)(b >> 1) ^ -(s32)(b & 1);
        cnt--;
        if (cmd == 1) {
            GROW(sr, sr_cap, sr_n + 1);
            sr[sr_n].pt0 = sp_n; sr[sr_n].n = 0; sr_n++;
        }
        if (sr_n == ring0) continue;   /* LineTo before any MoveTo */
        GROW(sp, sp_cap, 2 * (sp_n + 1));
        sp[2 * sp_n] = clamp16(cx * sc); sp[2 * sp_n + 1] = clamp16(cy * sc);
        sp_n++;
        sr[sr_n - 1].n++;
    }
    /* drop degenerate rings */
    u32 need = gtype == 3 ? 3 : gtype == 2 ? 2 : 1, w = ring0;
    for (u32 i = ring0; i < sr_n; i++) if (sr[i].n >= need) sr[w++] = sr[i];
    sr_n = w;
    if (sr_n == ring0) return 1;

    GROW(sf, sf_cap, sf_n + 1);
    of_t *o = &sf[sf_n++];
    o->layer = layer; o->cls = cls; o->flags = flags; o->gtype = (u8)gtype;
    o->rank = (u16)rank; o->nring = (u16)MIN(sr_n - ring0, 65535); o->ring0 = ring0; o->name = name;
    return 1;
}

static int decode_layer(const u8 *p, const u8 *e, int tz) {
    u8 layer = OL_NONE;
    u32 extent = OSM_EXTENT, nk = 0, nv = 0;
    const u8 *q = p, *s, *se;
    while (q < e) {   /* pass 1: name, extent, keys, values */
        u64 key = pb_var(&q, e);
        u32 f = (u32)(key >> 3), wt = key & 7;
        if (f == 1 && wt == 2) { if (!pb_bytes(&q, e, &s, &se)) return 0; layer = layer_code(s, (u32)(se - s)); }
        else if (f == 3 && wt == 2) { if (!pb_bytes(&q, e, &s, &se)) return 0; GROW(lk, lk_cap, nk + 1); lk[nk++] = key_code(s, (u32)(se - s)); }
        else if (f == 4 && wt == 2) { if (!pb_bytes(&q, e, &s, &se)) return 0; GROW(lv, lv_cap, 2 * nv + 2); lv[2 * nv] = s; lv[2 * nv + 1] = se; nv++; }
        else if (f == 5 && wt == 0) extent = (u32)pb_var(&q, e);
        else if (!pb_skip(&q, e, wt)) return 0;
    }
    if (layer == OL_NONE || (layer == OL_BUILDING && tz < 13)) return 1;
    GROW(lvc, lvc_cap, nv + 1);
    for (u32 i = 0; i < nv; i++) lvc[i] = 255;
    double sc = (double)OSM_EXTENT / (extent ? extent : OSM_EXTENT);
    q = p;
    while (q < e) {   /* pass 2: features */
        u64 key = pb_var(&q, e);
        u32 f = (u32)(key >> 3), wt = key & 7;
        if (f == 2 && wt == 2) {
            if (!pb_bytes(&q, e, &s, &se)) return 0;
            if (!decode_feature(s, se, layer, nk, nv, sc)) return 0;
        } else if (!pb_skip(&q, e, wt)) return 0;
    }
    return 1;
}

static void *dup_bytes(const void *src, u32 n) {
    void *d = xmalloc(n ? n : 1);
    if (d && n) copy_bytes(d, src, n);
    return d;
}

static int decode_tile(otile_t *t, const u8 *buf, u32 len) {
    sf_n = sr_n = sp_n = sn_n = 0;
    const u8 *p = buf, *e = buf + len, *s, *se;
    while (p < e) {
        u64 key = pb_var(&p, e);
        u32 f = (u32)(key >> 3), wt = key & 7;
        if (f == 3 && wt == 2) {
            if (!pb_bytes(&p, e, &s, &se) || !decode_layer(s, se, t->z)) return 0;
        } else if (!pb_skip(&p, e, wt)) return 0;
    }
    t->f = dup_bytes(sf, sf_n * sizeof(of_t));
    t->r = dup_bytes(sr, sr_n * sizeof(or_t));
    t->p = dup_bytes(sp, sp_n * 2 * sizeof(s16));
    t->names = dup_bytes(sn, sn_n);
    if (!t->f || !t->r || !t->p || !t->names) { otile_clear(t); return 0; }
    t->nf = sf_n; t->nr = sr_n; t->np = sp_n; t->nn = sn_n;
    t->bytes = sf_n * sizeof(of_t) + sr_n * sizeof(or_t) + sp_n * 4 + sn_n + 64;
    osm_mem += t->bytes;
    return 1;
}

/* ---- tile cache and requests --------------------------------------------------- */
static int osm_active(void) { return osm_url[0] && V.z >= OSM_MIN_VIEWZ; }

static int osm_tz(void) {   /* 512 px tiles: tile zoom is one below view zoom */
    int z = (int)floor_(V.z - 1.0);
    return CLAMP(z, 0, OSM_MAXZ);
}

static u32 wrap_x(int x, int z) { int n = 1 << z; x %= n; if (x < 0) x += n; return (u32)x; }

static void osm_range(int z, int *x0, int *y0, int *x1, int *y1) {
    double n = (double)(1 << z);
    *x0 = (int)floor_(V.vx0 * n); *x1 = (int)floor_((V.vx0 + V.W / V.scale) * n);
    *y0 = (int)floor_(V.vy0 * n); *y1 = (int)floor_((V.vy0 + V.H / V.scale) * n);
    *y0 = CLAMP(*y0, 0, (1 << z) - 1); *y1 = CLAMP(*y1, 0, (1 << z) - 1);
    if (*x1 - *x0 > 15) *x1 = *x0 + 15;
}

static otile_t *otile_evictable(void) {
    otile_t *best = 0;
    for (int i = 0; i < OSM_SLOTS; i++) {
        otile_t *t = &otiles[i];
        if ((t->state == 2 || t->state == 3) && t->used != osm_epoch && (!best || t->used < best->used)) best = t;
    }
    return best;
}

static otile_t *otile_slot(void) {
    for (int i = 0; i < OSM_SLOTS; i++) if (!otiles[i].state) return &otiles[i];
    otile_t *t = otile_evictable();
    if (t) { otile_clear(t); t->state = 0; }
    return t;
}

static void osm_trim(void) {
    while (osm_mem > OSM_MEM_CAP) {
        otile_t *t = otile_evictable();
        if (!t) break;
        otile_clear(t); t->state = 0;
    }
}

static void osm_request(otile_t *t, int z, u32 x, u32 y) {
    char url[192]; sb_t b; sb_init(&b, url, sizeof(url));
    sb_s(&b, osm_url); sb_c(&b, '/'); sb_i(&b, z); sb_c(&b, '/'); sb_i(&b, x); sb_c(&b, '/'); sb_i(&b, y); sb_s(&b, ".pbf");
    t->state = 1; t->z = (u8)z; t->x = x; t->y = y; t->used = osm_epoch;
    osm_inflight++;
    request(F_OSM, (u32)(t - otiles), url, 0);
}

/* every frame: keep visible tiles (and the ancestors standing in for them) and request missing ones, centre first */
static void osm_pump(void) {
    if (!osm_active()) return;
    osm_epoch++;
    int z = osm_tz(), x0, y0, x1, y1;
    osm_range(z, &x0, &y0, &x1, &y1);
    struct { int x, y; float d; } want[256];
    int nw = 0;
    double cxn = V.cx * (1 << z) - 0.5, cyn = V.cy * (1 << z) - 0.5;
    for (int ty = y0; ty <= y1; ty++)
        for (int tx = x0; tx <= x1; tx++) {
            otile_t *t = otile_find(z, wrap_x(tx, z), (u32)ty);
            if (t) t->used = osm_epoch;
            if (!t || t->state != 2) {
                int az = z, ax = tx, ay = ty;
                while (az > 0 && z - az < 6) {
                    az--; ax >>= 1; ay >>= 1;
                    otile_t *a = otile_find(az, wrap_x(ax, az), (u32)ay);
                    if (a && a->state == 2) { a->used = osm_epoch; break; }
                }
            }
            if ((!t || (t->state == 3 && now_ms >= t->retry_ms)) && nw < 256) {
                want[nw].x = tx; want[nw].y = ty;
                want[nw].d = (float)((tx - cxn) * (tx - cxn) + (ty - cyn) * (ty - cyn));
                nw++;
            }
        }
    while (osm_inflight < OSM_INFLIGHT && nw > 0) {
        int bi = 0;
        for (int i = 1; i < nw; i++) if (want[i].d < want[bi].d) bi = i;
        u32 wx = wrap_x(want[bi].x, z), wy = (u32)want[bi].y;
        want[bi] = want[--nw];
        otile_t *t = otile_find(z, wx, wy);
        if (!t) t = otile_slot();
        if (!t) break;
        osm_request(t, z, wx, wy);
    }
}

static void osm_loaded(u32 idx, char *buf, u32 len, int status) {
    int ok = status >= 200 && status < 300;
    if (idx < OSM_SLOTS && otiles[idx].state == 1) {
        otile_t *t = &otiles[idx];
        if (osm_inflight > 0) osm_inflight--;
        if (status == 404 || (ok && (!buf || !len))) t->state = 2;   /* nothing there */
        else if (ok) {
            if (!decode_tile(t, (const u8 *)buf, len)) logs("plotter: could not decode an OSM tile");
            t->state = 2;
        } else { t->state = 3; t->retry_ms = now_ms + 20000; }
        osm_dirty = 1;
        osm_trim();
    }
    xfree(buf);
}

/* ---- drawing ------------------------------------------------------------------- */
typedef struct { const otile_t *t; double ox, oy, k; } tdraw_t;

static int od_ring(const tdraw_t *d, const or_t *r, float tol) {
    if (!scr_reserve(r->n)) return 0;
    const s16 *p = d->t->p + 2 * r->pt0;
    int m = 0;
    float lx = 0, ly = 0;
    for (u32 i = 0; i < r->n; i++) {
        float x = (float)(d->ox + p[2 * i] * d->k), y = (float)(d->oy + p[2 * i + 1] * d->k);
        if (m && i + 1 < r->n) {
            float dx = x - lx, dy = y - ly;
            if (dx < tol && dx > -tol && dy < tol && dy > -tol) continue;
        }
        scr[2 * m] = x; scr[2 * m + 1] = y; m++;
        lx = x; ly = y;
    }
    return m;
}

static void od_areas(const tdraw_t *d, u8 layer, int cls, u32 color, float alpha) {
    const otile_t *t = d->t;
    int any = 0;
    for (u32 i = 0; i < t->nf; i++) {
        const of_t *f = &t->f[i];
        if (f->layer != layer || f->gtype != 3 || (cls >= 0 && f->cls != cls)) continue;
        for (u32 r = 0; r < f->nring; r++) {
            int m = od_ring(d, &t->r[f->ring0 + r], 0.6f);
            if (m >= 3) { acc_poly(&ACC, scr, m); any = 1; }
        }
    }
    if (any) acc_fill(&ACC, BASE, color, alpha);
}

static void od_lines(const tdraw_t *d, u8 layer, int cls, u8 fmask, u8 fval, float width, u32 color, float alpha, float dash) {
    const otile_t *t = d->t;
    int any = 0;
    for (u32 i = 0; i < t->nf; i++) {
        const of_t *f = &t->f[i];
        if (f->layer != layer || f->gtype != 2 || (cls >= 0 && f->cls != cls) || (f->flags & fmask) != fval) continue;
        for (u32 r = 0; r < f->nring; r++) {
            int m = od_ring(d, &t->r[f->ring0 + r], 0.5f);
            if (m < 2) continue;
            if (dash > 0) acc_dashed(&ACC, scr, m, width, dash, dash * 0.75f);
            else acc_stroke(&ACC, scr, m, 0, width, width > 2.2f);
            any = 1;
        }
    }
    if (any) acc_fill(&ACC, BASE, color, alpha);
}

static void od_outlines(const tdraw_t *d, u8 layer, u32 color, float width, float alpha) {
    const otile_t *t = d->t;
    int any = 0;
    for (u32 i = 0; i < t->nf; i++) {
        const of_t *f = &t->f[i];
        if (f->layer != layer || f->gtype != 3) continue;
        for (u32 r = 0; r < f->nring; r++) {
            int m = od_ring(d, &t->r[f->ring0 + r], 0.6f);
            if (m >= 3) { acc_stroke(&ACC, scr, m, 1, width, 0); any = 1; }
        }
    }
    if (any) acc_fill(&ACC, BASE, color, alpha);
}

/* road styles, motorway .. path */
#define NROAD 9
static const float road_w14[NROAD] = { 7, 6, 5.5f, 4.5f, 4, 3, 1.8f, 1.2f, 1.0f };
static const float road_minz[NROAD] = { 5.5f, 6.5f, 8.5f, 9.5f, 10.5f, 13.5f, 14.5f, 15, 15.5f };
static const u32 road_fill[NROAD] = {
    RGB(244, 182, 140), RGB(248, 206, 158), RGB(251, 226, 175), RGB(254, 242, 200), RGB(255, 255, 255),
    RGB(255, 255, 255), RGB(255, 255, 255), RGB(178, 155, 128), RGB(168, 150, 135) };
static const u32 road_case[NROAD] = {
    RGB(196, 128, 96), RGB(200, 150, 110), RGB(196, 165, 120), RGB(180, 168, 135), RGB(185, 180, 175),
    RGB(190, 186, 180), RGB(195, 192, 186), RGB(178, 155, 128), RGB(168, 150, 135) };

static float zpow(double e) { return (float)exp_(e * 0.69314718055994531); }

static void osm_draw_tile(const tdraw_t *d, int cx0, int cy0, int cx1, int cy1) {
    float u = V.dpr, z = (float)V.z;
    acc_clip(&ACC, cx0, cy0, cx1, cy1);
    fill_rect(BASE, V.W, V.H, cx0, cy0, cx1, cy1, C_LAND, 1);

    if (z >= 7) od_areas(d, OL_LANDCOVER, K_WOOD, RGB(214, 228, 200), 1);
    if (z >= 9) od_areas(d, OL_LANDCOVER, K_WETLAND, RGB(216, 230, 224), 1);
    if (z >= 10) od_areas(d, OL_LANDCOVER, K_GRASS, RGB(228, 236, 214), 1);
    od_areas(d, OL_LANDCOVER, K_ICE, RGB(246, 249, 252), 1);
    if (z >= 9) od_areas(d, OL_LANDCOVER, K_SAND, RGB(240, 232, 205), 1);
    if (z >= 11) od_areas(d, OL_LANDCOVER, K_ROCK, RGB(228, 224, 218), 1);
    if (z >= 10) od_areas(d, OL_LANDUSE, K_RESIDENTIAL, RGB(234, 230, 224), 1);
    if (z >= 12) {
        od_areas(d, OL_LANDUSE, K_COMMERCIAL, RGB(240, 229, 229), 1);
        od_areas(d, OL_LANDUSE, K_INDUSTRIAL, RGB(235, 228, 236), 1);
        od_areas(d, OL_LANDUSE, K_CEMETERY, RGB(214, 226, 206), 1);
        od_areas(d, OL_LANDUSE, K_HOSPITAL, RGB(246, 226, 226), 1);
        od_areas(d, OL_LANDUSE, K_SCHOOL, RGB(242, 236, 216), 1);
        od_areas(d, OL_LANDUSE, K_MILITARY, RGB(242, 224, 222), 1);
        od_areas(d, OL_LANDUSE, K_PITCH, RGB(206, 232, 200), 1);
    }
    /* protected areas can cover whole regions: outline only (city parks are landcover grass) */
    if (z >= 8) od_outlines(d, OL_PARK, RGB(120, 170, 110), 0.9f * u, 0.45f);
    if (z >= 10) od_areas(d, OL_AEROWAY, K_AERODROME, RGB(232, 230, 238), 1);
    if (z >= 12) od_areas(d, OL_AEROWAY, K_APRON, RGB(218, 218, 226), 1);

    /* water */
    od_areas(d, OL_WATER, -1, C_OCEAN, 1);
    u32 wcol = RGB(160, 194, 222);
    if (z >= 8) od_lines(d, OL_WATERWAY, K_RIVER, 0, 0, CLAMP(1.0f * zpow((z - 10) * 0.6), 0.8f, 14.0f) * u, wcol, 1, 0);
    if (z >= 11) od_lines(d, OL_WATERWAY, K_CANAL, 0, 0, CLAMP(0.8f * zpow((z - 11) * 0.6), 0.7f, 10.0f) * u, wcol, 1, 0);
    if (z >= 12.5f) od_lines(d, OL_WATERWAY, K_STREAM, 0, 0, CLAMP(0.6f * zpow((z - 13) * 0.5), 0.5f, 3.0f) * u, wcol, 1, 0);

    if (z >= 15) od_areas(d, OL_BUILDING, -1, RGB(222, 214, 204), 1);

    /* runways and taxiways: real widths, about 45 m and 20 m */
    double s_, c_;
    sincos_(merc_lat(V.cy) * PI / 180, &s_, &c_);
    float px_per_m = (float)(V.scale / (40075016.686 * (c_ > 0.05 ? c_ : 0.05)));
    if (z >= 9) {
        od_areas(d, OL_AEROWAY, K_RUNWAY, RGB(172, 172, 184), 1);
        od_lines(d, OL_AEROWAY, K_RUNWAY, 0, 0, MAX(45 * px_per_m, 1.6f * u), RGB(172, 172, 184), 1, 0);
    }
    if (z >= 12) {
        od_areas(d, OL_AEROWAY, K_TAXIWAY, RGB(192, 192, 204), 1);
        od_lines(d, OL_AEROWAY, K_TAXIWAY, 0, 0, MAX(20 * px_per_m, 0.8f * u), RGB(192, 192, 204), 1, 0);
    }

    /* roads: tunnels faded, then casings, then fills from minor to major */
    float w[NROAD]; int vis[NROAD], cased[NROAD];
    for (int c = 0; c < NROAD; c++) {
        vis[c] = z >= road_minz[c];
        w[c] = MAX(road_w14[c] * zpow((z - 14) * 0.65), 0.55f) * u;
        cased[c] = c < 7 && (c < 3 ? z >= 9 : c < 5 ? z >= 12.5f : z >= 14.5f);
    }
    for (int c = NROAD - 1; c >= 0; c--)
        if (vis[c] && c < 7 && z >= 12) od_lines(d, OL_ROAD, K_MOTORWAY + c, OF_TUNNEL, OF_TUNNEL, w[c], road_case[c], 0.35f, 0);
    for (int c = NROAD - 1; c >= 0; c--)
        if (vis[c] && cased[c]) od_lines(d, OL_ROAD, K_MOTORWAY + c, OF_TUNNEL, 0, w[c] + (z >= 11 ? 1.6f : 1.0f) * u, road_case[c], 1, 0);
    for (int c = NROAD - 1; c >= 0; c--) {
        if (!vis[c]) continue;
        float dash = c >= 7 ? 3.5f * u : 0;
        u32 col = cased[c] ? road_fill[c] : c >= 4 && c <= 6 ? RGB(212, 207, 200) : road_case[c];   /* thin uncased streets stay light */
        od_lines(d, OL_ROAD, K_MOTORWAY + c, OF_TUNNEL, 0, w[c], col, z < 10 ? 0.85f : 1, dash);
    }
    if (z >= 10) od_lines(d, OL_ROAD, K_RAIL, OF_TUNNEL, 0, 1.4f * u, RGB(150, 150, 162), 0.9f, 0);
    if (z >= 14) od_lines(d, OL_ROAD, K_RAIL, OF_TUNNEL, 0, 0.7f * u, RGB(255, 255, 255), 1, 5 * u);
    if (z >= 12) od_lines(d, OL_ROAD, K_TRANSIT, OF_TUNNEL, 0, 1.0f * u, RGB(160, 160, 176), 0.9f, 0);

    acc_region();
}

/* screen edge of tile column/row `i` at zoom z: shared by neighbours, so no seams */
static int tile_edge(double i, int z, double v0) { return (int)floor_((i / (1 << z) - v0) * V.scale + 0.5); }

static tdraw_t tile_view(const otile_t *t, int az, int ax, int ay) {
    tdraw_t d;
    d.t = t;
    d.ox = ((double)ax / (1 << az) - V.vx0) * V.scale;
    d.oy = ((double)ay / (1 << az) - V.vy0) * V.scale;
    d.k = V.scale / ((double)(1 << az) * OSM_EXTENT);
    return d;
}

static void osm_draw(void) {
    if (!osm_active()) { osm_used = 0; return; }
    if (reg_labels) osm_used = 0;   /* a partial redraw keeps the full one's verdict */
    int z = osm_tz(), x0, y0, x1, y1;
    osm_range(z, &x0, &y0, &x1, &y1);
    for (int ty = y0; ty <= y1; ty++)
        for (int tx = x0; tx <= x1; tx++) {
            int cx0 = MAX(tile_edge(tx, z, V.vx0), reg_x0), cx1 = MIN(tile_edge(tx + 1, z, V.vx0), reg_x1);
            int cy0 = MAX(tile_edge(ty, z, V.vy0), reg_y0), cy1 = MIN(tile_edge(ty + 1, z, V.vy0), reg_y1);
            if (cx1 <= cx0 || cy1 <= cy0) continue;
            int az = z, ax = tx, ay = ty;
            otile_t *t = otile_find(z, wrap_x(tx, z), (u32)ty);
            while ((!t || t->state != 2) && az > 0 && z - az < 6) {
                az--; ax >>= 1; ay >>= 1;
                t = otile_find(az, wrap_x(ax, az), (u32)ay);
            }
            if (!t || t->state != 2) continue;
            tdraw_t d = tile_view(t, az, ax, ay);
            osm_draw_tile(&d, cx0, cy0, cx1, cy1);
            osm_used = 1;
        }
}

/* ---- labels -------------------------------------------------------------------- */
/* glyph rotated about the label origin (ox, oy); local x runs along the text */
static void glyph_rot(const glyph_t *g, float lx0, float ly0, float ox, float oy, float c, float s, u32 color, float alpha) {
    if (!g->w || !g->h) return;
    const u8 *bits = glyph_bits + g->off;
    float bx0 = 1e9f, by0 = 1e9f, bx1 = -1e9f, by1 = -1e9f;
    for (int k = 0; k < 4; k++) {
        float lx = lx0 + ((k & 1) ? g->w : 0), ly = ly0 + ((k & 2) ? g->h : 0);
        float X = ox + lx * c - ly * s, Y = oy + lx * s + ly * c;
        bx0 = fminf_(bx0, X); by0 = fminf_(by0, Y); bx1 = MAX(bx1, X); by1 = MAX(by1, Y);
    }
    int ix0 = MAX((int)floor_(bx0), 0), ix1 = MIN((int)ceil_(bx1), V.W - 1);
    int iy0 = MAX((int)floor_(by0), 0), iy1 = MIN((int)ceil_(by1), V.H - 1);
    for (int Y = iy0; Y <= iy1; Y++)
        for (int X = ix0; X <= ix1; X++) {
            float dx = X + 0.5f - ox, dy = Y + 0.5f - oy;
            float lx = dx * c + dy * s - lx0 - 0.5f, ly = -dx * s + dy * c - ly0 - 0.5f;
            if (lx <= -1 || ly <= -1 || lx >= g->w || ly >= g->h) continue;
            int xi = (int)floor_(lx), yi = (int)floor_(ly);
            float fx = lx - xi, fy = ly - yi, a = 0;
            for (int q = 0; q < 4; q++) {
                int xx = xi + (q & 1), yy = yi + (q >> 1);
                if (xx < 0 || yy < 0 || xx >= g->w || yy >= g->h) continue;
                a += bits[yy * g->w + xx] * ((q & 1) ? fx : 1 - fx) * ((q >> 1) ? fy : 1 - fy);
            }
            if (a > 2) blend(BASE + Y * V.W + X, color, a * (1.0f / 255) * alpha);
        }
}

static void text_rot(int f, float ox, float oy, float c, float s, const char *t, u32 color, float alpha) {
    float pen = 0;
    for (; *t; t++) {
        const glyph_t *g = &glyphs[fonts[f].first + glyph_index((u8)*t)];
        glyph_rot(g, pen + g->x, g->y, ox, oy, c, s, color, alpha);
        pen += g->adv64 / 64.0f;
    }
}

static void text_rot_halo(int f, float ox, float oy, float c, float s, const char *t, u32 color, u32 halo, float r) {
    static const s8 off[8][2] = { { -1, -1 }, { 0, -1 }, { 1, -1 }, { -1, 0 }, { 1, 0 }, { -1, 1 }, { 0, 1 }, { 1, 1 } };
    for (int k = 0; k < 8; k++) text_rot(f, ox + off[k][0] * r, oy + off[k][1] * r, c, s, t, halo, 0.6f);
    text_rot(f, ox, oy, c, s, t, color, 1);
}

/* the same street is often split into many features: label each name once per ~300 px */
static struct { u32 h; float x, y; } placed[512];
static int nplaced;

static u32 name_hash(const char *s) { u32 h = 2166136261u; while (*s) h = (h ^ (u8)*s++) * 16777619u; return h; }

static int near_placed(u32 h, float x, float y, float dist) {
    for (int i = 0; i < nplaced; i++) {
        float dx = placed[i].x - x, dy = placed[i].y - y;
        if (placed[i].h == h && dx * dx + dy * dy < dist * dist) return 1;
    }
    return 0;
}

/* straightest long run of the polyline in scr[0..m): its chord carries the label */
static int line_label(int m, const char *name, int f, u32 color, u32 halo) {
    float u = V.dpr, tw = text_width(f, name), need = tw + 12 * u;
    float asc = fonts[f].ascent, desc = fonts[f].descent, h = asc + desc;
    int bi0 = -1, bi1 = -1;
    float best = 0;
    int i0 = 0;
    float pdx = 0, pdy = 0, plen = 0;
    for (int i = 1; i <= m; i++) {
        int brk = i == m;
        float dx = 0, dy = 0, len = 0;
        if (!brk) {
            dx = scr[2 * i] - scr[2 * i - 2]; dy = scr[2 * i + 1] - scr[2 * i - 1];
            len = (float)sqrt_(dx * dx + dy * dy);
            if (i > 1 && len > 0 && plen > 0 && (dx * pdx + dy * pdy) / (len * plen) < 0.94f) brk = 1;
        }
        if (brk) {
            int e = i - 1;
            float cx = scr[2 * e] - scr[2 * i0], cy = scr[2 * e + 1] - scr[2 * i0 + 1];
            float chord = (float)sqrt_(cx * cx + cy * cy);
            if (chord >= need && chord > best) { best = chord; bi0 = i0; bi1 = e; }
            i0 = i - 1;
        }
        if (len > 0) { pdx = dx; pdy = dy; plen = len; }
    }
    if (bi0 < 0) return 0;
    float ax = scr[2 * bi0], ay = scr[2 * bi0 + 1], bx = scr[2 * bi1], by = scr[2 * bi1 + 1];
    float mx = (ax + bx) / 2, my = (ay + by) / 2, c = (bx - ax) / best, s = (by - ay) / best;
    if (c < 0) { c = -c; s = -s; }
    if (mx < 0 || my < 0 || mx > V.W || my > V.H) return 0;
    u32 hsh = name_hash(name);
    if (near_placed(hsh, mx, my, 320 * u)) return 0;
    int nb = (int)(tw / h) + 1;
    float half = h * 0.55f + 1.5f * u;
    for (int k = 0; k <= nb; k++) {
        float t = -tw / 2 + tw * k / nb, px = mx + c * t, py = my + s * t;
        if (!box_free(px - half, py - half, px + half, py + half)) return 0;
    }
    for (int k = 0; k <= nb; k++) {
        float t = -tw / 2 + tw * k / nb, px = mx + c * t, py = my + s * t;
        box_add(px - half, py - half, px + half, py + half);
    }
    float lx = -tw / 2, ly = (asc - desc) / 2;
    if (s < 0.03f && s > -0.03f)   /* level: the sharper upright renderer */
        draw_text_halo(BASE, V.W, V.H, f, mx + lx, my + ly, name, color, halo, 1.2f * u);
    else text_rot_halo(f, mx + lx * c - ly * s, my + lx * s + ly * c, c, s, name, color, halo, 1.2f * u);
    if (nplaced < 512) { placed[nplaced].h = hsh; placed[nplaced].x = mx; placed[nplaced].y = my; nplaced++; }
    return 1;
}

typedef struct { float pri; u16 tile; u32 fi; } lab_t;
#define MAX_LABS 4096
static lab_t *labs;

static float place_minz(u8 cls) {
    switch (cls) {
    case K_STATE: return 6;
    case K_CITY: return 6;
    case K_TOWN: return 8.5f;
    case K_ISLAND: return 10;
    case K_VILLAGE: return 11;
    case K_SUBURB: return 11.5f;
    case K_HAMLET: return 13;
    case K_NEIGHBOURHOOD: return 14.5f;
    }
    return 99;
}

/* pass 0: places and water names; pass 1: street, river and canal names */
static void osm_labels(int pass) {
    if (!osm_used || !osm_active()) return;
    if (!labs && !(labs = xmalloc(MAX_LABS * sizeof(lab_t)))) return;
    float z = (float)V.z, u = V.dpr;
    int tz = osm_tz(), x0, y0, x1, y1, n = 0;
    osm_range(tz, &x0, &y0, &x1, &y1);
    static struct { int ax, ay; } where[OSM_SLOTS];
    for (int ty = y0; ty <= y1; ty++)
        for (int tx = x0; tx <= x1; tx++) {
            otile_t *t = otile_find(tz, wrap_x(tx, tz), (u32)ty);
            if (!t || t->state != 2) continue;
            int ti = (int)(t - otiles);
            where[ti].ax = tx; where[ti].ay = ty;
            for (u32 i = 0; i < t->nf && n < MAX_LABS; i++) {
                const of_t *f = &t->f[i];
                if (!f->name) continue;
                float pri;
                if (pass == 0 && f->layer == OL_PLACE) {
                    if (z < place_minz(f->cls) || (f->cls == K_STATE && z > 8.5f)) continue;
                    pri = f->cls * 1000.0f + f->rank - (f->flags & OF_CAPITAL ? 500 : 0);
                } else if (pass == 0 && f->layer == OL_WATERNAME) {
                    if (z < (f->cls == K_LAKE || f->cls == K_OTHER ? 10.5f : 6)) continue;
                    pri = 60000.0f + f->rank;
                } else if (pass == 1 && f->layer == OL_ROADNAME) {
                    int c = f->cls - K_MOTORWAY;
                    if (z < (c <= 1 ? 11 : c <= 4 ? 13 : c == 5 ? 14.5f : 16)) continue;
                    pri = 80000.0f + c * 100;
                } else if (pass == 1 && f->layer == OL_WATERWAY) {
                    if (z < (f->cls == K_RIVER ? 11 : 14)) continue;
                    pri = 90000.0f;
                } else continue;
                labs[n].pri = pri; labs[n].tile = (u16)ti; labs[n].fi = i; n++;
            }
        }
    /* shell sort by priority */
    for (int gap = n / 2; gap > 0; gap /= 2)
        for (int i = gap; i < n; i++) {
            lab_t v = labs[i];
            int j = i;
            while (j >= gap && labs[j - gap].pri > v.pri) { labs[j] = labs[j - gap]; j -= gap; }
            labs[j] = v;
        }
    if (pass == 0) nplaced = 0;
    for (int li = 0; li < n; li++) {
        const otile_t *t = &otiles[labs[li].tile];
        const of_t *f = &t->f[labs[li].fi];
        const char *name = t->names + f->name - 1;
        tdraw_t d = tile_view(t, tz, where[labs[li].tile].ax, where[labs[li].tile].ay);
        if (f->layer == OL_ROADNAME || f->layer == OL_WATERWAY) {
            int water = f->layer == OL_WATERWAY, fs = font_pick(0, (z >= 16.5f ? 13 : 11) * u);
            for (u32 r = 0; r < f->nring; r++) {
                int m = od_ring(&d, &t->r[f->ring0 + r], 0.5f);
                if (m >= 2 && line_label(m, name, fs, water ? RGB(60, 100, 160) : RGB(55, 55, 65), RGB(255, 255, 255))) break;
            }
            continue;
        }
        /* point label: only from the tile that owns the point (neighbours repeat it in their buffer) */
        const s16 *p = t->p + 2 * t->r[f->ring0].pt0;
        if (p[0] < 0 || p[1] < 0 || p[0] >= OSM_EXTENT || p[1] >= OSM_EXTENT) continue;
        float x = (float)(d.ox + p[0] * d.k), y = (float)(d.oy + p[1] * d.k);
        if (x < -60 || y < -20 || x > V.W + 60 || y > V.H + 20) continue;
        int dot = f->layer == OL_PLACE && (f->cls == K_CITY || f->cls == K_TOWN || f->cls == K_VILLAGE || f->cls == K_HAMLET);
        int bold = f->layer == OL_PLACE && f->cls == K_CITY;
        float px = f->cls == K_CITY ? (z >= 10 ? 16 : 13) : f->cls == K_TOWN ? 13 : f->cls == K_STATE ? 13 : 11;
        int fs = font_pick(bold, px * u);
        u32 col = f->layer == OL_WATERNAME ? RGB(60, 100, 160)
                : f->cls == K_STATE || f->cls == K_SUBURB || f->cls == K_NEIGHBOURHOOD ? RGB(105, 105, 120) : RGB(35, 35, 45);
        float tw = text_width(fs, name), asc = fonts[fs].ascent, desc = fonts[fs].descent, pad = 2 * u;
        float r = 2.6f * u, lx, ly, bx0, by0, bx1, by1;
        if (dot) {
            lx = x + r + 3 * u; ly = y + (asc - desc) / 2 - u;
            bx0 = x - r - pad; by0 = MIN(y - r, ly - asc) - pad; bx1 = lx + tw + pad; by1 = MAX(y + r, ly + desc) + pad;
        } else {
            lx = x - tw / 2; ly = y + (asc - desc) / 2;
            bx0 = lx - pad; by0 = ly - asc - pad; bx1 = lx + tw + pad; by1 = ly + desc + pad;
        }
        if (!box_free(bx0, by0, bx1, by1)) continue;
        box_add(bx0, by0, bx1, by1);
        if (dot) {
            acc_disc(&ACC, x, y, r, 12);
            acc_fill(&ACC, BASE, RGB(255, 255, 255), 1);
            acc_disc(&ACC, x, y, r * 0.62f, 12);
            acc_fill(&ACC, BASE, RGB(70, 70, 80), 1);
        }
        draw_text_halo(BASE, V.W, V.H, fs, lx, ly, name, col, RGB(255, 255, 255), 1.4f * u);
    }
}
