/* Minimal pull-style JSON reader over a byte buffer (no allocation). */

typedef struct { const char *p, *e; int err; } js_t;

static void js_init(js_t *j, const char *p, u32 n) { j->p = p; j->e = p + n; j->err = 0; }

static int js_peek(js_t *j) {
    while (j->p < j->e && (*j->p == ' ' || *j->p == '\n' || *j->p == '\r' || *j->p == '\t')) j->p++;
    return j->p < j->e ? (u8)*j->p : -1;
}

static int js_eat(js_t *j, char c) {
    if (js_peek(j) == (u8)c) { j->p++; return 1; }
    return 0;
}

/* string into out (truncated, NUL terminated); returns full length or -1 */
static int js_str(js_t *j, char *out, u32 cap) {
    if (!js_eat(j, '"')) { j->err = 1; return -1; }
    u32 n = 0;
    while (j->p < j->e) {
        char c = *j->p++;
        if (c == '"') {
            if (out && cap) out[n < cap - 1 ? n : cap - 1] = 0;
            return (int)n;
        }
        if (c == '\\') {
            if (j->p >= j->e) break;
            char e = *j->p++;
            if (e == 'n') c = '\n';
            else if (e == 't') c = '\t';
            else if (e == 'u') { j->p += 4; if (j->p > j->e) break; c = '?'; }
            else c = e;
        }
        if (out && n + 1 < cap) out[n] = c;
        n++;
    }
    j->err = 1;
    return -1;
}

static double js_num(js_t *j) {
    js_peek(j);
    const char *p = j->p;
    int neg = 0;
    if (p < j->e && (*p == '-' || *p == '+')) { neg = *p == '-'; p++; }
    if (p >= j->e || ((*p < '0' || *p > '9') && *p != '.')) { j->err = 1; return __builtin_nan(""); }
    double v = 0;
    while (p < j->e && *p >= '0' && *p <= '9') v = v * 10 + (*p++ - '0');
    if (p < j->e && *p == '.') {
        p++;
        double f = 0.1;
        while (p < j->e && *p >= '0' && *p <= '9') { v += (*p++ - '0') * f; f *= 0.1; }
    }
    if (p < j->e && (*p == 'e' || *p == 'E')) {
        p++;
        int en = 0, ex = 0;
        if (p < j->e && (*p == '-' || *p == '+')) { en = *p == '-'; p++; }
        while (p < j->e && *p >= '0' && *p <= '9') ex = ex * 10 + (*p++ - '0');
        double m = 1;
        for (int i = 0; i < ex && i < 400; i++) m *= 10;
        v = en ? v / m : v * m;
    }
    j->p = p;
    return neg ? -v : v;
}

static void js_skip(js_t *j);

/* object/array iteration: start with js_eat(j,'{') and first = 1 */
static int js_member(js_t *j, int *first, char *key, u32 cap) {
    if (j->err) return 0;
    if (js_eat(j, '}')) return 0;
    if (!*first && !js_eat(j, ',')) { j->err = 1; return 0; }
    *first = 0;
    if (js_str(j, key, cap) < 0) return 0;
    if (!js_eat(j, ':')) { j->err = 1; return 0; }
    return 1;
}

static int js_elem(js_t *j, int *first) {
    if (j->err) return 0;
    if (js_eat(j, ']')) return 0;
    if (!*first && !js_eat(j, ',')) { j->err = 1; return 0; }
    *first = 0;
    return js_peek(j) >= 0;
}

static void js_skip(js_t *j) {
    int c = js_peek(j);
    int first = 1;
    if (c == '"') js_str(j, 0, 0);
    else if (c == '{') { j->p++; while (js_member(j, &first, 0, 0)) js_skip(j); }
    else if (c == '[') { j->p++; while (js_elem(j, &first)) js_skip(j); }
    else if (c == 't' || c == 'f' || c == 'n') { while (j->p < j->e && *j->p >= 'a' && *j->p <= 'z') j->p++; }
    else if (c >= 0) js_num(j);
    else j->err = 1;
}

/* string or null into out; returns 1 for a string */
static int js_str_or_null(js_t *j, char *out, u32 cap) {
    if (js_peek(j) == '"') return js_str(j, out, cap) >= 0;
    js_skip(j);
    if (cap) out[0] = 0;
    return 0;
}
