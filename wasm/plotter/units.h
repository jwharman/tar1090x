/* Display units (Options > Units). Everything is kept in feet, knots and
 * nautical miles; these convert and name the units for display only. */

static int unit_alt;    /* 0 feet, 1 metres (vertical rate in m/s) */
static int unit_spd;    /* 0 knots, 1 km/h, 2 mph */
static int unit_dist;   /* 0 nautical miles, 1 kilometres, 2 statute miles */

static const char *alt_unit(void) { return unit_alt ? "m" : "ft"; }
static double alt_conv(double ft) { return unit_alt ? ft * 0.3048 : ft; }
static void fmt_altv(sb_t *b, double ft) { sb_thou(b, (s64)round_(alt_conv(ft))); }

static const char *spd_unit(void) { return unit_spd == 1 ? "km/h" : unit_spd == 2 ? "mph" : "kt"; }
static double spd_conv(double kt) { return unit_spd == 1 ? kt * 1.852 : unit_spd == 2 ? kt * 1.150779 : kt; }
static void fmt_spd(sb_t *b, double kt) { sb_i(b, (s64)round_(spd_conv(kt))); }

static const char *dist_unit(void) { return unit_dist == 1 ? "km" : unit_dist == 2 ? "mi" : "nm"; }
static double dist_conv(double nm) { return unit_dist == 1 ? nm * 1.852 : unit_dist == 2 ? nm * 1.150779 : nm; }
static double dist_nm(double d) { return d / dist_conv(1); }   /* display units back to nm */
static void fmt_dist(sb_t *b, double nm, int dec) { sb_f(b, dist_conv(nm), dec); }

/* vertical rate: "+1,200 ft/min" or "+6.1 m/s"; short: "fpm" */
static void fmt_vs(sb_t *b, double fpm, int short_unit) {
    if (fpm > 0) sb_c(b, '+');
    if (unit_alt) { sb_f(b, fpm * 0.3048 / 60, 1); sb_s(b, " m/s"); }
    else { sb_thou(b, (s64)fpm); sb_s(b, short_unit ? " fpm" : " ft/min"); }
}
