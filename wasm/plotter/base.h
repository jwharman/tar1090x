/* Freestanding basics for the plotter: types, imports, heap, strings, math. */

typedef unsigned char u8;
typedef signed char s8;
typedef unsigned short u16;
typedef short s16;
#define NAN_F (__builtin_nanf(""))   /* "not sent" */
#define ISNAN_F(x) ((x) != (x))
typedef unsigned int u32;
typedef int s32;
typedef unsigned long long u64;
typedef long long s64;
typedef unsigned long size_t;

#define EXPORT(name) __attribute__((export_name(#name)))
#define IMPORT(name) __attribute__((import_module("env"), import_name(#name)))
#define PAGE 65536u
#define PI 3.14159265358979323846
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define CLAMP(v, lo, hi) ((v) < (lo) ? (lo) : (v) > (hi) ? (hi) : (v))

/* ---- the whole JavaScript surface: seven calls out ------------------------ */
IMPORT(fetch) void js_fetch(u32 id, const char *url, u32 len);
IMPORT(log) void js_log(const char *msg, u32 len);
IMPORT(cursor) void js_cursor(u32 kind);
IMPORT(open) void js_open(const char *url, u32 len);
IMPORT(post) void js_post(u32 id, const char *url, u32 len, const char *body, u32 blen);   /* JSON POST, answer via fetched */
IMPORT(store) void js_store(const char *s, u32 len);   /* keep the settings line for the next visit */
IMPORT(page) void js_page(u32 kind, const char *s, u32 len);   /* 0 page URL query, 1 notification, 2 ask to allow notifications, 3 the board page's selected aircraft, 4 open a URL in a new tab */

/* clang may emit calls to these for struct copies and zeroing */
void *memcpy(void *d, const void *s, size_t n) {
    u8 *dp = d; const u8 *sp = s;
    while (n--) *dp++ = *sp++;
    return d;
}
void *memmove(void *d, const void *s, size_t n) {
    u8 *dp = d; const u8 *sp = s;
    if (dp < sp) while (n--) *dp++ = *sp++;
    else { dp += n; sp += n; while (n--) *--dp = *--sp; }
    return d;
}
int memcmp(const void *a, const void *b, size_t n) {
    const u8 *p = a, *q = b;
    for (; n; n--, p++, q++) if (*p != *q) return *p - *q;
    return 0;
}
void *memset(void *d, int c, size_t n) {
    u8 *dp = d;
    while (n--) *dp++ = (u8)c;
    return d;
}
/* bulk-memory instructions for the large copies */
static inline void copy_bytes(void *d, const void *s, u32 n) { __builtin_memcpy(d, s, n); }
static inline void zero_bytes(void *d, u32 n) { __builtin_memset(d, 0, n); }

/* ---- heap: address-ordered first-fit free list with coalescing ----------- */
extern unsigned char __heap_base;
#define HDR 16u
typedef struct blk { u32 size; struct blk *next; } blk_t;
static blk_t *free_list;
static u32 heap_top;

static int grow_to(u32 end) {
    u32 have = __builtin_wasm_memory_size(0) * PAGE;
    if (end <= have) return 1;
    return __builtin_wasm_memory_grow(0, (end - have + PAGE - 1) / PAGE) != (size_t)-1;
}

static void *xmalloc(u32 n) {
    if (!heap_top) heap_top = ((u32)(size_t)&__heap_base + 15) & ~15u;
    n = (n + HDR + 15) & ~15u;
    blk_t **pp = &free_list;
    for (blk_t *b = *pp; b; pp = &b->next, b = *pp) {
        if (b->size < n) continue;
        if (b->size - n >= 64) {
            blk_t *r = (blk_t *)((u8 *)b + n);
            r->size = b->size - n;
            r->next = b->next;
            *pp = r;
            b->size = n;
        } else {
            *pp = b->next;
        }
        return (u8 *)b + HDR;
    }
    if (!grow_to(heap_top + n)) return 0;
    blk_t *b = (blk_t *)(size_t)heap_top;
    b->size = n;
    heap_top += n;
    return (u8 *)b + HDR;
}

static void xfree(void *p) {
    if (!p) return;
    blk_t *b = (blk_t *)((u8 *)p - HDR), *prev = 0, *cur = free_list;
    while (cur && cur < b) { prev = cur; cur = cur->next; }
    b->next = cur;
    if (prev) prev->next = b; else free_list = b;
    if (cur && (u8 *)b + b->size == (u8 *)cur) { b->size += cur->size; b->next = cur->next; }
    if (prev && (u8 *)prev + prev->size == (u8 *)b) { prev->size += b->size; prev->next = b->next; b = prev; }
    /* hand the top block back to the bump pointer */
    if ((u32)(size_t)b + b->size == heap_top) {
        blk_t **pp = &free_list;
        while (*pp && *pp != b) pp = &(*pp)->next;
        if (*pp) *pp = b->next;
        heap_top = (u32)(size_t)b;
    }
}

static void *xcalloc(u32 n) {
    void *p = xmalloc(n);
    if (p) zero_bytes(p, n);
    return p;
}

/* ---- strings ------------------------------------------------------------- */
static u32 slen(const char *s) { u32 n = 0; while (s[n]) n++; return n; }
static int seq(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return *a == *b; }
static int scmp(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return (u8)*a - (u8)*b; }
static void scpy(char *d, const char *s, u32 cap) {
    u32 i = 0;
    if (!cap) return;
    while (s[i] && i + 1 < cap) { d[i] = s[i]; i++; }
    d[i] = 0;
}
static void trim_right(char *s) { u32 n = slen(s); while (n && s[n - 1] == ' ') s[--n] = 0; }
static char upper(char c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }

/* small printf-free formatting into a caller buffer */
typedef struct { char *p; u32 n, cap; } sb_t;
static void sb_init(sb_t *b, char *buf, u32 cap) { b->p = buf; b->n = 0; b->cap = cap; buf[0] = 0; }
static void sb_c(sb_t *b, char c) { if (b->n + 1 < b->cap) { b->p[b->n++] = c; b->p[b->n] = 0; } }
static void sb_s(sb_t *b, const char *s) { while (*s) sb_c(b, *s++); }
static void sb_i(sb_t *b, s64 v) {
    char t[24]; int k = 0;
    if (v < 0) { sb_c(b, '-'); v = -v; }
    do { t[k++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (k) sb_c(b, t[--k]);
}
/* fixed decimals, rounded */
static void sb_f(sb_t *b, double v, int dec) {
    if (v != v) { sb_s(b, "n/a"); return; }
    if (v < 0) { sb_c(b, '-'); v = -v; }
    double m = 1; for (int i = 0; i < dec; i++) m *= 10;
    s64 x = (s64)(v * m + 0.5);
    sb_i(b, x / (s64)m);
    if (dec) {
        sb_c(b, '.');
        s64 f = x % (s64)m;
        for (s64 d = (s64)m / 10; d >= 1; d /= 10) { sb_c(b, (char)('0' + (f / d) % 10)); }
    }
}
/* integer with thousands separators */
static void sb_thou(sb_t *b, s64 v) {
    char t[32]; int k = 0, g = 0;
    int neg = v < 0; if (neg) v = -v;
    do { if (g == 3) { t[k++] = ','; g = 0; } t[k++] = (char)('0' + v % 10); v /= 10; g++; } while (v);
    if (neg) sb_c(b, '-');
    while (k) sb_c(b, t[--k]);
}

static void logs(const char *s) { js_log(s, slen(s)); }

/* ---- math (no libm) ------------------------------------------------------ */
static inline double fabs_(double x) { return __builtin_fabs(x); }
static inline double floor_(double x) { return __builtin_floor(x); }
static inline double ceil_(double x) { return __builtin_ceil(x); }
static inline double sqrt_(double x) { return __builtin_sqrt(x); }
static inline double round_(double x) { return __builtin_floor(x + 0.5); }
static inline float fminf_(float a, float b) { return a < b ? a : b; }

/* sin and cos of r for |r| <= pi/4 */
static double ksin(double r) {
    double r2 = r * r;
    return r * (1 + r2 * (-1.0 / 6 + r2 * (1.0 / 120 + r2 * (-1.0 / 5040 + r2 * (1.0 / 362880
        + r2 * (-1.0 / 39916800 + r2 * (1.0 / 6227020800.0 + r2 * (-1.0 / 1307674368000.0))))))));
}
static double kcos(double r) {
    double r2 = r * r;
    return 1 + r2 * (-0.5 + r2 * (1.0 / 24 + r2 * (-1.0 / 720 + r2 * (1.0 / 40320 + r2 * (-1.0 / 3628800
        + r2 * (1.0 / 479001600 + r2 * (-1.0 / 87178291200.0 + r2 * (1.0 / 20922789888000.0))))))));
}
static void sincos_(double x, double *s, double *c) {
    double k = round_(x * (2 / PI));
    double r = (x - k * 1.57079632673412561417) - k * 6.07710050650619224932e-11;
    int q = ((int)(s64)k) & 3;
    double sr = ksin(r), cr = kcos(r);
    switch (q) {
    case 0: *s = sr; *c = cr; break;
    case 1: *s = cr; *c = -sr; break;
    case 2: *s = -sr; *c = -cr; break;
    default: *s = -cr; *c = sr; break;
    }
}
static double sin_(double x) { double s, c; sincos_(x, &s, &c); return s; }
static double cos_(double x) { double s, c; sincos_(x, &s, &c); return c; }

static double atan_(double x) {
    int neg = x < 0; if (neg) x = -x;
    int inv = x > 1; if (inv) x = 1 / x;
    double off = 0;
    if (x > 0.26794919243112270) { /* tan(pi/12) */
        off = PI / 6;
        x = (x * 1.73205080756887729 - 1) / (1.73205080756887729 + x);
    }
    double x2 = x * x, t = x, s = 0;
    for (int k = 1; k <= 25; k += 2) { s += t / k; t *= -x2; }
    s += off;
    if (inv) s = PI / 2 - s;
    return neg ? -s : s;
}
static double atan2_(double y, double x) {
    if (x > 0) return atan_(y / x);
    if (x < 0) return atan_(y / x) + (y >= 0 ? PI : -PI);
    return y > 0 ? PI / 2 : y < 0 ? -PI / 2 : 0;
}
static double asin_(double x) { return atan2_(x, sqrt_(MAX(0, 1 - x * x))); }

static double exp_(double x) {
    if (x > 709) return 1e308;
    if (x < -745) return 0;
    double k = round_(x * 1.44269504088896340736);
    double r = (x - k * 0.693147180369123816490) - k * 1.90821492927058770002e-10;
    double s = 1, t = 1;
    for (int i = 1; i <= 13; i++) { t *= r / i; s += t; }
    union { double d; u64 u; } v;
    v.u = (u64)((s64)k + 1023) << 52;
    return s * v.d;
}
static double log_(double x) {
    if (x <= 0) return -1e308;
    union { double d; u64 u; } v = { x };
    int e = (int)((v.u >> 52) & 0x7ff) - 1023;
    v.u = (v.u & 0x000fffffffffffffull) | 0x3ff0000000000000ull; /* mantissa in [1,2) */
    double m = v.d;
    if (m > 1.41421356237309504880) { m *= 0.5; e++; }
    double s = (m - 1) / (m + 1), s2 = s * s, t = s, sum = 0;
    for (int k = 1; k <= 23; k += 2) { sum += t / k; t *= s2; }
    return 2 * sum + e * 0.693147180559945309417;
}

/* Web Mercator in the unit square: x east, y south */
#define MERC_LAT_LIMIT 85.05112878
static double merc_x(double lon) { return (lon + 180) / 360; }
static double merc_y(double lat) {
    lat = CLAMP(lat, -MERC_LAT_LIMIT, MERC_LAT_LIMIT);
    double s = sin_(lat * PI / 180);
    return 0.5 - log_((1 + s) / (1 - s)) / (4 * PI);
}
static double merc_lon(double x) { return x * 360 - 180; }
static double merc_lat(double y) { return (2 * atan_(exp_(PI * (1 - 2 * y))) - PI / 2) * 180 / PI; }

/* great-circle distance (nm) and initial bearing (deg) */
static double gc_dist_nm(double lat1, double lon1, double lat2, double lon2) {
    double p1 = lat1 * PI / 180, p2 = lat2 * PI / 180;
    double dp = p2 - p1, dl = (lon2 - lon1) * PI / 180;
    double a = sin_(dp / 2) * sin_(dp / 2) + cos_(p1) * cos_(p2) * sin_(dl / 2) * sin_(dl / 2);
    return 2 * atan2_(sqrt_(a), sqrt_(MAX(0, 1 - a))) * 3440.065;
}
static double gc_bearing(double lat1, double lon1, double lat2, double lon2) {
    double p1 = lat1 * PI / 180, p2 = lat2 * PI / 180, dl = (lon2 - lon1) * PI / 180;
    double b = atan2_(sin_(dl) * cos_(p2), cos_(p1) * sin_(p2) - sin_(p1) * cos_(p2) * cos_(dl)) * 180 / PI;
    return b < 0 ? b + 360 : b;
}
/* point at distance (nm) and bearing (deg) */
static void gc_dest(double lat, double lon, double nm, double brg, double *olat, double *olon) {
    double d = nm / 3440.065, p1 = lat * PI / 180, l1 = lon * PI / 180, t = brg * PI / 180;
    double sp1, cp1, sd, cd, st, ct;
    sincos_(p1, &sp1, &cp1); sincos_(d, &sd, &cd); sincos_(t, &st, &ct);
    double p2 = asin_(sp1 * cd + cp1 * sd * ct);
    double l2 = l1 + atan2_(st * sd * cp1, cd - sp1 * sin_(p2));
    *olat = p2 * 180 / PI;
    *olon = l2 * 180 / PI;
}
