/* FIS-B weather tied to an aircraft: the METAR at its destination (from the
 * route lookup), the advisories (SIGMET, AIRMET, G-AIRMET, CWA, TFR, NOTAM)
 * whose area it is inside, and pilot reports near it at about its altitude.
 * Used by the info panel and the hover tooltip. */

static const char *cat_names[] = { "", "VFR", "MVFR", "IFR", "LIFR" };

/* the last airport of the route ("KOKC - KDFW" gives KDFW) */
static int route_dest(const ac_t *a, char *out, u32 cap) {
    const char *r = route_of(a), *last = r;
    for (const char *p = r; *p; p++) if (p[0] == ' ' && p[1] == '-' && p[2] == ' ') last = p + 3;
    u32 n = 0;
    while (last[n] && last[n] != ' ' && n + 1 < cap) { out[n] = last[n]; n++; }
    out[n] = 0;
    return n >= 3;
}

static const ftext_t *dest_metar(const char *id) {
    const ftext_t *m = metar_of(id);
    if (!m && slen(id) == 4 && id[0] == 'K') m = metar_of(id + 1);
    return m;
}

static int in_ring(const float *pts, int n, double lat, double lon) {
    int in = 0;
    for (int a = 0, b = n - 1; a < n; b = a++) {
        double ya = pts[2 * a], xa = pts[2 * a + 1], yb = pts[2 * b], xb = pts[2 * b + 1];
        if ((ya > lat) != (yb > lat) && lon < (xb - xa) * (lat - ya) / (yb - ya) + xa) in = !in;
    }
    return in;
}

/* advisories whose area holds the aircraft (and its altitude, where given) */
static int areas_at(const ac_t *a, sb_t *out) {
    if (!a->has_pos) return 0;
    double now = fb_wall();
    int n = 0;
    for (u32 i = 0; i < freport_n && n < 6; i++) {
        const freport_t *r = &freports[i];
        if (!r->used || !is_twgo(r->pid) || r->pid == 13) continue;
        for (int k = 0; k < r->nshapes; k++) {
            const fshape_t *s = &r->shapes[k];
            if (!shape_active(s, now)) continue;
            int in = s->shape == SH_CIRCLE ? gc_dist_nm(s->clat, s->clon, a->lat, a->lon) <= s->rnm
                : s->shape == SH_POLYGON && s->npts >= 3 && in_ring(s->pts, s->npts, a->lat, a->lon);
            if (!in) continue;
            if (s->hi > 0 && !s->agl && a->has_alt && !a->ground && (a->alt < s->lo - 500 || a->alt > s->hi + 500)) continue;
            if (n) sb_s(out, ", ");
            sb_s(out, product_name(r->pid));
            if (s->element) { sb_c(out, ' '); sb_s(out, GA_ELEMENTS[s->element - 1]); }
            else if (r->loc[0]) { sb_c(out, ' '); sb_s(out, r->loc); }
            n++;
            break;
        }
    }
    return n;
}

/* weather lines for the aircraft; compact for the tooltip */
static void wx_lines(dstr_t *s, const ac_t *a, int compact) {
    if (!fisb_on) return;
    char line[200], id[8]; sb_t b;
    if (route_dest(a, id, sizeof(id))) {
        const ftext_t *m = dest_metar(id);
        if (m && m->text) {
            sb_init(&b, line, sizeof(line));
            sb_s(&b, "Destination "); sb_s(&b, id);
            if (m->cat) { sb_s(&b, " "); sb_s(&b, cat_names[m->cat]); }
            if (!compact) { sb_s(&b, ": "); sb_s(&b, m->text); }
            ds_line(s, 0, line);
        }
    }
    sb_init(&b, line, sizeof(line));
    sb_s(&b, "Inside ");
    if (areas_at(a, &b)) ds_line(s, 0, line);
    if (!a->has_pos) return;
    int shown = 0;
    for (u32 i = 0; i < ftext_n && shown < (compact ? 2 : 4); i++) {
        ftext_t *t = &ftexts[i];
        if (!t->used || t->kind != TK_PIREP || !t->has_pos || !t->text) continue;
        double d = gc_dist_nm(a->lat, a->lon, t->lat, t->lon);
        if (d > 60) continue;
        static pirep_t p;
        pirep_parse(t->text, &p);
        if (p.alt_ft > 0 && a->has_alt && !a->ground && (p.alt_ft - a->alt > 4000 || a->alt - p.alt_ft > 4000)) continue;
        sb_init(&b, line, sizeof(line));
        sb_s(&b, "PIREP "); fmt_dist(&b, d, 0); sb_c(&b, ' '); sb_s(&b, dist_unit());
        if (p.f[3][0]) { sb_c(&b, ' '); sb_s(&b, p.f[3]); }
        if (p.f[2][0]) { sb_s(&b, " FL"); sb_s(&b, p.f[2]); }
        if (p.f[8][0]) { sb_s(&b, "  TB "); sb_s(&b, p.f[8]); }
        if (p.f[9][0]) { sb_s(&b, "  IC "); sb_s(&b, p.f[9]); }
        if (!p.f[8][0] && !p.f[9][0] && p.f[4][0]) { sb_s(&b, "  SK "); sb_s(&b, p.f[4]); }
        if (p.urgent) sb_s(&b, "  (urgent)");
        ds_line(s, 0, line);
        shown++;
    }
}
