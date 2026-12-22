/*
 * tar1090 WebAssembly plotter: a complete map and aircraft display rendered in
 * WebAssembly. It draws its own base map (Natural Earth, packed into
 * html/basemap.bin, with OpenStreetMap vector tiles for detail from zoom 6), range rings, place labels, aircraft icons, trails, labels
 * and the user interface into an RGBA framebuffer; it parses data/aircraft.json
 * and the aircraft database itself and decides what to fetch and when.
 *
 * The page's JavaScript is only a loader (html/index.html): it copies the
 * framebuffer to a canvas, forwards pointer/wheel/key events, and performs the
 * fetches this module asks for. Imports: fetch, log, cursor, open.
 *
 * Build: wasm/build.sh (clang --target=wasm32, no libc, no Emscripten).
 */

#include "base.h"
#include "raster.h"
#include "json.h"

/* ---- view and buffers ---------------------------------------------------- */
typedef struct {
    int W, H;               /* device pixels */
    float dpr;
    double cx, cy;          /* view centre, mercator unit square */
    double z;               /* zoom level (256 px tiles at 1x) */
    double scale;           /* device px per mercator unit */
    double vx0, vy0;        /* mercator of the top-left pixel */
} view_t;

static view_t V = { 0, 0, 1, 0.5, 0.5, 3, 0, 0, 0 };
static u32 *FB, *BASE, *MAPBUF;   /* MAPBUF: BASE before the weather, for redrawing only the weather */
static acc_t ACC;

#include "icons_data.h"
#include "map.h"
#include "units.h"
#include "aircraft.h"
#include "replay.h"
#include "history.h"
#include "routes.h"

static void view_update(void) {
    V.z = CLAMP(V.z, 2.0, 18.0);
    V.scale = 256.0 * V.dpr * exp_(V.z * 0.69314718055994531);
    double hy = V.H / 2.0 / V.scale;
    V.cy = CLAMP(V.cy, MIN(hy, 0.5), MAX(1 - hy, 0.5));
    if (V.cx < 0) V.cx += 1;
    if (V.cx > 1) V.cx -= 1;
    V.vx0 = V.cx - V.W / 2.0 / V.scale;
    V.vy0 = V.cy - V.H / 2.0 / V.scale;
}

/* ---- app state ----------------------------------------------------------- */
static char cfg[2048];
static char basemap_url[128] = "basemap.bin", classic_url[128] = "classic.html";
static int base_dirty = 1, overlay_dirty = 1;
/* area of BASE being redrawn: everything, or a strip uncovered while dragging */
static int reg_x0, reg_y0, reg_x1 = 1 << 30, reg_y1 = 1 << 30, reg_labels = 1;
static void acc_region(void) { acc_clip(&ACC, reg_x0, reg_y0, reg_x1, reg_y1); }
static double base_vx0, base_vy0, base_scale;
static int base_valid, base_partial;
static double now_ms, last_overlay_ms;
static double fisb_last_expire_frame, fisb_redraw_ms;
static double rx_lat, rx_lon;
static int have_rx, rx_requested, ac_inflight, basemap_requested;
static int no_rx;   /* receiver.json came without a position: a server that only collects other receivers' feeds */
static double refresh_ms = 1000, last_ac_request, last_rx_request;
static int fetch_errors;
static int start_view;      /* lat/lon/zoom given in the config (page URL) */
static double start_lat = 1000, start_lon = 1000, start_zoom = 0;
static double cursor_x = -1, cursor_y = -1;
static int embed;            /* board.html's surface map: the map only, no panels (boardpage.h) */
static int compact;          /* phone-sized window: toolbar wraps, list along the bottom, one Options column */
static float toolbar_y1, buttons_x0;   /* bottom and left of the toolbar rows */
static int dragging, moved, pinching;
static int show_stats;       /* statistics panel (S) */
static int touch_input;      /* the last pointer down was a finger */
static float bars_h;         /* a phone: room kept at the bottom for the replay or weather bar */
static float sheet_y0;       /* a phone: the top of the selected aircraft's details, along the bottom */
static u32 follow_addr;      /* page URL icao=: select and centre once it has a position */

/* ---- range rings and receiver -------------------------------------------- */
#define RING_PTS 181
#define NRINGS 5
static int ring_step = 100;   /* nm between range rings, 0: none (Options) */
static double ring_nm[NRINGS];   /* ring_step in the distance unit, as nm */
static double ring_xy[NRINGS][RING_PTS][2];

static void rings_build(void) {
    for (int r = 0; r < NRINGS; r++) {
        ring_nm[r] = dist_nm(ring_step * (r + 1));
        for (int k = 0; k < RING_PTS; k++) {
            double lat, lon;
            gc_dest(rx_lat, rx_lon, ring_nm[r], 360.0 * k / (RING_PTS - 1), &lat, &lon);
            ring_xy[r][k][0] = merc_x(lon);
            ring_xy[r][k][1] = merc_y(lat);
        }
    }
}

static void draw_rings(void) {
    if (!have_rx) return;
    static float pts[RING_PTS * 2];
    float u = V.dpr;
    int f = font_pick(0, 11 * u);
    for (int r = 0; r < NRINGS && ring_step; r++) {
        for (int k = 0; k < RING_PTS; k++) {
            pts[2 * k] = (float)((ring_xy[r][k][0] - V.vx0) * V.scale);
            pts[2 * k + 1] = (float)((ring_xy[r][k][1] - V.vy0) * V.scale);
        }
        acc_stroke(&ACC, pts, RING_PTS, 0, 1.1f * u, 0);
        acc_fill(&ACC, BASE, RGB(70, 90, 140), 0.75f);
        if (!reg_labels) continue;
        char t[16]; sb_t b; sb_init(&b, t, sizeof(t)); sb_i(&b, ring_step * (r + 1)); sb_c(&b, ' '); sb_s(&b, dist_unit());
        float tw = text_width(f, t);
        draw_text_halo(BASE, V.W, V.H, f, pts[0] - tw / 2, pts[1] - 3 * u, t, RGB(60, 75, 120), RGB(255, 255, 255), 1.3f * u);
    }
    float x = (float)((merc_x(rx_lon) - V.vx0) * V.scale), y = (float)((merc_y(rx_lat) - V.vy0) * V.scale);
    acc_rect(&ACC, x - 4 * u, y - 4 * u, x + 4 * u, y + 4 * u);
    acc_fill(&ACC, BASE, RGB(255, 255, 255), 1);
    acc_rect(&ACC, x - 2.6f * u, y - 2.6f * u, x + 2.6f * u, y + 2.6f * u);
    acc_fill(&ACC, BASE, RGB(30, 40, 70), 1);
}

/* ---- base layer: everything that only changes with the view --------------- */
#define C_OCEAN RGB(170, 200, 222)
#define C_LAND RGB(241, 238, 230)
#include "osm.h"
#include "aero.h"
#include "terrain.h"
#include "fisb.h"
#include "fisb_draw.h"
#include "wxlink.h"

/* Dark mode: invert lightness and keep hue and saturation (c + L' - L per
 * channel), with the new lightness squeezed into 22..221 so land, water and
 * text keep their contrast without going black or white. */
static void dark_rect(u32 *buf, int x0, int y0, int x1, int y1) {
    x0 = MAX(x0, 0); y0 = MAX(y0, 0); x1 = MIN(x1, V.W); y1 = MIN(y1, V.H);
    for (int y = y0; y < y1; y++) {
        u32 *p = buf + y * V.W;
        for (int x = x0; x < x1; x++) {
            u32 v = p[x];
            int r = v & 255, g = (v >> 8) & 255, b = (v >> 16) & 255;
            int mx = MAX(r, MAX(g, b)), mn = MIN(r, MIN(g, b)), l = (mx + mn) >> 1;
            int d = 22 + (((255 - l) * 200) >> 8) - l;
            r = CLAMP(r + d, 0, 255); g = CLAMP(g + d, 0, 255); b = CLAMP(b + d, 0, 255);
            p[x] = (v & 0xff000000u) | (u32)r | ((u32)g << 8) | ((u32)b << 16);
        }
    }
}

/* draw the map into BASE inside [x0, x1) x [y0, y1); labels only for a full redraw */
static void render_area(int x0, int y0, int x1, int y1, int labels) {
    reg_x0 = x0; reg_y0 = y0; reg_x1 = x1; reg_y1 = y1; reg_labels = labels;
    fill_rect(BASE, V.W, V.H, x0, y0, x1, y1, C_OCEAN, 1);
    acc_region();
    float u = V.dpr;
    if (map_ready) {
        draw_area_layer(V.z < 3.5 ? L_LAND110 : L_LAND50, C_LAND);
        if (V.z >= 3) draw_area_layer(L_LAKES, C_OCEAN);
    }
    osm_draw();   /* OpenStreetMap tiles over the Natural Earth fallback */
    if (map_ready) {
        if (!osm_used) {
            draw_line_layer(V.z < 3.5 ? L_LAND110 : L_LAND50, RGB(120, 150, 175), 0.9f * u, 0.9f, 0);
            if (V.z >= 3) draw_line_layer(L_LAKES, RGB(130, 160, 185), 0.7f * u, 0.8f, 0);
        }
        float fade = V.z >= 10 ? 0.55f : 0.9f;
        draw_line_layer(L_STATES, RGB(160, 150, 170), 0.9f * u, fade, 0);
        draw_line_layer(L_BORDERS, RGB(120, 105, 135), 1.5f * u, fade + 0.1f, 0);
        if (V.z >= 4) draw_line_layer(L_ARTCC, RGB(190, 120, 205), 1.0f * u, 0.85f, 6 * u);
    }
    relief_draw(x0, y0, x1, y1);
    draw_outline();
    draw_bands();
    draw_aero();
    draw_obstacles();
    draw_rings();
    if (labels) {
        nboxes = 0;
        /* keep map labels out from under the info panel, toolbar and bottom legend */
        box_add(0, 0, 270 * u, 130 * u);
        box_add(buttons_x0, 0, V.W, toolbar_y1 + 4 * u);
        box_add(0, V.H - 34 * u, V.W, V.H);
        int small = font_pick(0, 11 * u);
        if (osm_used) osm_labels(0);
        else if (map_ready) draw_places(L_CITIES, V.z >= 7 ? font_pick(0, 12.5f * u) : small, RGB(70, 70, 80), RGB(40, 40, 50), 0, 0.0f, 400);
        if (map_ready) draw_places(L_AIRPORTS, small, RGB(60, 90, 170), RGB(40, 60, 130), 1, 0.0f, 200);
        if (osm_used) osm_labels(1);
    }
    if (dark_map) dark_rect(BASE, x0, y0, x1, y1);
    if (MAPBUF) for (int y = MAX(y0, 0); y < MIN(y1, V.H); y++) copy_bytes(MAPBUF + y * V.W + MAX(x0, 0), BASE + y * V.W + MAX(x0, 0), (u32)(MIN(x1, V.W) - MAX(x0, 0)) * 4);
    acc_region();
    fisb_draw();   /* weather keeps its own colours */
    reg_x0 = 0; reg_y0 = 0; reg_x1 = 1 << 30; reg_y1 = 1 << 30; reg_labels = 1;
    acc_noclip(&ACC);
}

/* the weather alone changed (a loop frame, new radar): redraw it over the saved map */
static void render_weather(void) {
    if (!MAPBUF || !base_valid || base_partial || base_scale != V.scale || base_vx0 != V.vx0 || base_vy0 != V.vy0) { base_dirty = 1; return; }
    copy_bytes(BASE, MAPBUF, (u32)V.W * (u32)V.H * 4);
    reg_x0 = 0; reg_y0 = 0; reg_x1 = V.W; reg_y1 = V.H; reg_labels = 1;
    acc_region();
    fisb_draw();
    reg_x0 = 0; reg_y0 = 0; reg_x1 = 1 << 30; reg_y1 = 1 << 30;
    acc_noclip(&ACC);
}

static void render_base(void) {
    render_area(0, 0, V.W, V.H, 1);
    base_vx0 = V.vx0; base_vy0 = V.vy0; base_scale = V.scale;
    base_valid = 1; base_partial = 0;
}

/* While dragging: move the finished image by whole pixels and draw only the
 * strips that come into view (without labels). A full redraw follows the drag. */
static int shift_base(void) {
    if (!base_valid || V.scale != base_scale) return 0;
    int ix = (int)round_((base_vx0 - V.vx0) * V.scale), iy = (int)round_((base_vy0 - V.vy0) * V.scale);
    if (ix * 2 >= V.W || -ix * 2 >= V.W || iy * 2 >= V.H || -iy * 2 >= V.H) return 0;
    V.cx += base_vx0 - ix / V.scale - V.vx0;   /* snap so the old image lines up exactly */
    V.cy += base_vy0 - iy / V.scale - V.vy0;
    view_update();
    if (fabs_((base_vx0 - V.vx0) * V.scale - ix) > 0.01 || fabs_((base_vy0 - V.vy0) * V.scale - iy) > 0.01) return 0;
    if (!ix && !iy) return 1;
    int W = V.W, H = V.H, dx0 = MAX(0, ix), n = W - (ix < 0 ? -ix : ix);
    for (int k = 0; k < H; k++) {
        int y = iy > 0 ? H - 1 - k : k, sy = y - iy;   /* order rows so sources are read before they are overwritten */
        if (sy < 0 || sy >= H) continue;
        __builtin_memmove(BASE + y * W + dx0, BASE + sy * W + dx0 - ix, (u32)n * 4);
        if (MAPBUF) __builtin_memmove(MAPBUF + y * W + dx0, MAPBUF + sy * W + dx0 - ix, (u32)n * 4);
    }
    if (ix > 0) render_area(0, 0, ix, H, 0);
    if (ix < 0) render_area(W + ix, 0, W, H, 0);
    if (iy > 0) render_area(0, 0, W, iy, 0);
    if (iy < 0) render_area(0, H + iy, W, H, 0);
    base_vx0 = V.vx0; base_vy0 = V.vy0;
    base_partial = 1;
    return 1;
}

/* ---- UI ----------------------------------------------------------------- */
typedef struct { float x0, y0, x1, y1; int id; } button_t;
enum { B_ZOOM_IN = 1, B_ZOOM_OUT, B_LABELS, B_TRAILS, B_TISB, B_HOME, B_LIST, B_FIND, B_REPLAY, B_AIRPORTS, B_STATS, B_OPTIONS, B_CLASSIC };
static const char *button_names[] = { "", "+", "-", "Labels", "Trails", "TIS-B", "Home", "List", "Find", "Replay", "Airports", "Stats", "Options", "Classic map" };
static button_t buttons[16];
static int nbuttons, hover_button;
static int show_list = -1;        /* aircraft list; -1: decide by window width at the first resize */
static int show_options, list_scroll, list_sort = 8 /* C_DIST */, list_desc;
static int show_board;            /* Airports board (airports.h) */

/* panels and buttons drawn this frame, recoloured together for dark mode */
static float ui_rects[48][4];
static int nui;
static void ui_rect(float x0, float y0, float x1, float y1) {
    if (nui < 48) { ui_rects[nui][0] = x0; ui_rects[nui][1] = y0; ui_rects[nui][2] = x1; ui_rects[nui][3] = y1; nui++; }
}
static int panel_at(float x, float y) {
    for (int i = 0; i < nui; i++) if (x >= ui_rects[i][0] && x < ui_rects[i][2] && y >= ui_rects[i][1] && y < ui_rects[i][3]) return 1;
    return 0;
}
static void panel(float x0, float y0, float x1, float y1) {
    ui_rect(x0, y0, x1, y1);
    fill_rect(FB, V.W, V.H, (int)x0, (int)y0, (int)x1, (int)y1, RGB(255, 255, 255), 0.92f);
    acc_rect(&ACC, x0, y0, x1, y1);
    acc_rect(&ACC, x1 - V.dpr, y0 + V.dpr, x0 + V.dpr, y1 - V.dpr); /* mirrored inner rect = hole */
    acc_fill(&ACC, FB, RGB(150, 155, 170), 1);
}

static void layout_buttons(void) {
    const char **names = button_names;
    float u = V.dpr, h = 28 * u, pad = 10 * u, gap = 6 * u;
    int f = font_pick(1, 12.5f * u);
    float x = V.W - pad, y = pad, left = compact ? pad : MIN(290 * u, V.W * 0.3f);
    nbuttons = 0;
    buttons_x0 = V.W;
    for (int id = B_CLASSIC; id >= B_ZOOM_IN; id--) {
        if (compact && touch_input && (id == B_ZOOM_IN || id == B_ZOOM_OUT)) continue;   /* a phone: pinch to zoom */
        if (embed && id != B_ZOOM_IN && id != B_ZOOM_OUT) continue;   /* board.html: only the zoom buttons */
        const char *nm = id == B_CLASSIC && compact ? "Classic" : names[id];
        float w = MAX(h, text_width(f, nm) + (compact ? 12 : 18) * u);
        if (x - w < left && x < V.W - pad) { x = V.W - pad; y += h + gap; }   /* wrap to another row */
        buttons[nbuttons].x1 = x; buttons[nbuttons].x0 = x - w;
        buttons[nbuttons].y0 = y; buttons[nbuttons].y1 = y + h;
        buttons[nbuttons].id = id;
        buttons_x0 = MIN(buttons_x0, x - w);
        nbuttons++;
        x -= w + gap;
    }
    toolbar_y1 = y + h;
}

static void draw_buttons(void) {
    const char **names = button_names;
    float u = V.dpr;
    int f = font_pick(1, 12.5f * u), fb = font_pick(1, 16 * u);
    for (int i = 0; i < nbuttons; i++) {
        button_t *b = &buttons[i];
        int on = (b->id == B_LABELS && labels_on()) || (b->id == B_TRAILS && show_all_trails) || (b->id == B_TISB && !hide_tisb)
            || (b->id == B_LIST && show_list > 0) || (b->id == B_OPTIONS && show_options)
            || (b->id == B_FIND && search_open) || (b->id == B_REPLAY && rp_on) || (b->id == B_STATS && show_stats)
            || (b->id == B_AIRPORTS && show_board);
        u32 bg = on ? RGB(40, 80, 170) : b->id == hover_button ? RGB(232, 238, 250) : RGB(255, 255, 255);
        fill_rect(FB, V.W, V.H, (int)b->x0, (int)b->y0, (int)b->x1, (int)b->y1, bg, 0.95f);
        ui_rect(b->x0, b->y0, b->x1, b->y1);
        acc_rect(&ACC, b->x0, b->y0, b->x1, b->y1);
        acc_rect(&ACC, b->x1 - u, b->y0 + u, b->x0 + u, b->y1 - u);
        acc_fill(&ACC, FB, RGB(140, 150, 175), 1);
        int ff = (b->id == B_ZOOM_IN || b->id == B_ZOOM_OUT) ? fb : f;
        const char *nm = b->id == B_CLASSIC && compact ? "Classic" : names[b->id];
        float tw = text_width(ff, nm);
        float ty = (b->y0 + b->y1) / 2 + (fonts[ff].ascent - fonts[ff].descent) / 2.0f - u;
        draw_text(FB, V.W, V.H, ff, (b->x0 + b->x1 - tw) / 2, ty, nm, on ? RGB(255, 255, 255) : RGB(30, 40, 70), 1);
    }
}

static int button_at(float x, float y) {
    for (int i = 0; i < nbuttons; i++)
        if (x >= buttons[i].x0 && x < buttons[i].x1 && y >= buttons[i].y0 && y < buttons[i].y1) return buttons[i].id;
    return 0;
}

#include "insights.h"
#include "airports.h"
#include "swim.h"
#include "surface.h"
#include "tracks.h"
#include "faa.h"
#include "logbook.h"
#include "filed.h"
#include "emergency.h"

/* text lines for the info panel */
#define MAXL 56
static char lines[MAXL][72];
static u8 line_font[MAXL];   /* 0 normal, 1 bold, 2 title */
static u32 line_color[MAXL];
static int nlines;
static sb_t *line_new(int font, u32 color) {
    static sb_t b;
    if (nlines >= MAXL) nlines = MAXL - 1;
    line_font[nlines] = (u8)font; line_color[nlines] = color;
    sb_init(&b, lines[nlines], sizeof(lines[0]));
    nlines++;
    return &b;
}

static float info_y1, info_x1, info_watch_y0, info_watch_y1, info_log_y0, info_log_y1;
static void draw_info(double now) {
    float u = V.dpr, pad = 10 * u, top = compact ? toolbar_y1 + 8 * u : pad;
    int fn = font_pick(0, 12.5f * u), fbd = font_pick(1, 12.5f * u), ft = font_pick(1, 16 * u);
    sb_t *b;
    nlines = 0;
    ac_t *a = selected_addr ? ac_find(selected_addr) : 0;
    int sheet = compact && a;   /* a phone: the details along the bottom, in place of the list */
    if (!sheet) {
        b = line_new(2, RGB(25, 35, 70)); sb_s(b, "wasm1090");
        if (rp_on) { sb_s(b, "  replay "); fmt_utc(b, rp_t * 1000, 0); line_color[nlines - 1] = RGB(170, 40, 40); }
    } else if (rp_on) { b = line_new(1, RGB(170, 40, 40)); sb_s(b, "Replay "); fmt_utc(b, rp_t * 1000, 0); }
    if (!compact || !a) {
        b = line_new(0, RGB(60, 65, 80));
        sb_i(b, total_ac); sb_s(b, " aircraft, "); sb_i(b, pos_ac); sb_s(b, " with positions");
        if (!compact) {
            b = line_new(0, tisb_ac ? C_TISB : RGB(60, 65, 80));
            sb_i(b, tisb_ac); sb_s(b, " TIS-B"); if (hide_tisb) sb_s(b, " (hidden, press B)");
            b = line_new(0, RGB(60, 65, 80));
        } else sb_s(b, ", ");
        sb_f(b, msg_rate, msg_rate < 100 ? 1 : 0); sb_s(b, " msg/s");
        if (fetch_errors > 2) sb_s(b, "   (data feed unreachable)");
        else if (!last_update_ms) sb_s(b, "   (waiting for data)");
        if (fisb_on && !compact) { b = line_new(0, RGB(60, 65, 80)); fisb_summary(b); }
        if (search_q[0] || flt_alt || flt_src != FS_ALL || flt_mil || list_ap_dir) {
            b = line_new(1, RGB(40, 80, 170)); sb_s(b, "Filtered");
            if (search_q[0]) { sb_s(b, ": \""); sb_s(b, search_q); sb_c(b, '"'); }
            if (list_ap_dir) {
                sb_s(b, search_q[0] ? ", " : ": ");
                sb_s(b, list_ap_dir == LA_ARR ? "arriving at " : list_ap_dir == LA_DEP ? "departing from " : "to or from ");
                sb_s(b, list_ap_id); sb_s(b, " (Airports)");
            }
            if (flt_alt || flt_src != FS_ALL || flt_mil) sb_s(b, " (Options)");
        }
    }
    info_watch_y0 = info_watch_y1 = info_log_y0 = info_log_y1 = 0;

    int watch_line = -1, log_line = -1;
    if (a) {
        b = line_new(-1, 0);
        b = line_new(2, RGB(15, 25, 60));
        sb_s(b, a->flight[0] ? a->flight : a->hex);
        if (a->military) sb_s(b, "  (military)");
        b = line_new(0, RGB(50, 55, 70));
        sb_s(b, "Hex "); for (const char *p = a->hex; *p; p++) sb_c(b, upper(*p));
        if (a->reg[0]) { sb_s(b, "   Reg "); sb_s(b, a->reg); }
        if (a->type[0]) { sb_s(b, "   Type "); sb_s(b, a->type); }
        if (a->type_long[0]) { b = line_new(0, RGB(50, 55, 70)); sb_s(b, a->type_long); }
        {   /* the route: the FAA flight plan's when there is one, else the route lookup's; then the filed route and fixes ahead */
            const char *rt = route_of(a);
            if (rt[0]) { b = line_new(1, RGB(40, 60, 110)); sb_s(b, "Route  "); sb_s(b, rt); if (swim_route(a->flight)[0]) sb_s(b, "   (FAA)"); }
            char fl[80]; sb_t fb2;
            for (int i = 0; i < (compact ? 2 : 4); i++) {
                sb_init(&fb2, fl, sizeof(fl));
                if (!filed_route_line(a, i, compact ? 44 : 60, &fb2)) break;
                b = line_new(0, RGB(60, 75, 110)); sb_s(b, fl);
            }
            sb_init(&fb2, fl, sizeof(fl));
            if (filed_next_fixes(a, compact ? 3 : 5, &fb2)) { b = line_new(0, RGB(60, 75, 110)); sb_s(b, fl); }
            sb_init(&fb2, fl, sizeof(fl));
            if (filed_approach(a, &fb2)) { b = line_new(0, RGB(60, 75, 110)); sb_s(b, fl); }
            double ed = swim_edct(a->flight);
            if (ed > 0) { b = line_new(1, RGB(190, 110, 20)); sb_s(b, "EDCT  "); fmt_utc(b, ed * 1000, 0); sb_s(b, "  (held by a delay program)"); }
        }
        { u32 iv = interest_bits(a); if (iv && interest_on) { b = line_new(1, RGB(150, 100, 0)); sb_s(b, "Interesting: "); interest_text(b, iv); } }
        b = line_new(1, RGB(30, 35, 50));
        sb_s(b, "Altitude  "); fmt_alt(b, a); if (a->has_alt && !a->ground) { sb_c(b, ' '); sb_s(b, alt_unit()); }
        if (a->has_rate && !a->ground) { sb_s(b, "   "); fmt_vs(b, a->rate, 0); }
        if (a->has_geom && !compact) { b = line_new(0, RGB(50, 55, 70)); sb_s(b, "Geometric  "); fmt_altv(b, a->alt_geom); sb_c(b, ' '); sb_s(b, alt_unit()); }
        if (a->nav_alt >= 0 || !ISNAN_F(a->xv[X_FMS]) || !ISNAN_F(a->xv[X_NAVH]) || a->nav_modes) {   /* what the crew set */
            b = line_new(0, RGB(50, 55, 70)); sb_s(b, "Selected  ");
            int any = 0;
            if (a->nav_alt >= 0) { fmt_altv(b, a->nav_alt); sb_c(b, ' '); sb_s(b, alt_unit()); any = 1; }
            if (!ISNAN_F(a->xv[X_FMS]) && a->xv[X_FMS] != a->nav_alt) { sb_s(b, any ? ", FMS " : "FMS "); fmt_altv(b, a->xv[X_FMS]); any = 1; }
            if (!ISNAN_F(a->xv[X_NAVH])) { sb_s(b, any ? "   hdg " : "hdg "); sb_i(b, (s64)(a->xv[X_NAVH] + 0.5f)); sb_c(b, (char)0xb0); any = 1; }
            if (!ISNAN_F(a->xv[X_QNH]) && !compact) { sb_s(b, "   QNH "); sb_f(b, a->xv[X_QNH], 1); }
            if (a->nav_modes) {
                static const char *mn[6] = { "AP", "VNAV", "ALT", "APP", "LNAV", "TCAS" };
                sb_s(b, any ? "   " : "");
                int k2 = 0; for (int i = 0; i < 6; i++) if (a->nav_modes & (1 << i)) { if (k2++) sb_c(b, ' '); sb_s(b, mn[i]); }
            }
        }
        b = line_new(1, RGB(30, 35, 50));
        sb_s(b, "Speed  "); if (a->has_gs) { fmt_spd(b, a->gs); sb_c(b, ' '); sb_s(b, spd_unit()); } else sb_s(b, "n/a");
        sb_s(b, "   Track  "); if (a->has_track) { sb_i(b, (s64)(a->track + 0.5f)); sb_c(b, (char)0xb0); } else sb_s(b, "n/a");
        if (!ISNAN_F(a->xv[X_IAS]) || !ISNAN_F(a->xv[X_TAS]) || !ISNAN_F(a->xv[X_MACH])) {   /* air data */
            b = line_new(0, RGB(50, 55, 70)); int any = 0;
            if (!ISNAN_F(a->xv[X_IAS])) { sb_s(b, "IAS "); fmt_spd(b, a->xv[X_IAS]); sb_c(b, ' '); sb_s(b, spd_unit()); any = 1; }
            if (!ISNAN_F(a->xv[X_TAS])) { sb_s(b, any ? "   TAS " : "TAS "); fmt_spd(b, a->xv[X_TAS]); sb_c(b, ' '); sb_s(b, spd_unit()); any = 1; }
            if (!ISNAN_F(a->xv[X_MACH])) { sb_s(b, any ? "   Mach " : "Mach "); sb_f(b, a->xv[X_MACH], 3); }
        }
        if (!ISNAN_F(a->xv[X_WS]) || !ISNAN_F(a->xv[X_OAT])) {   /* wind and temperature, worked out by readsb from the air data */
            b = line_new(0, RGB(50, 55, 70)); int any = 0;
            if (!ISNAN_F(a->xv[X_WS]) && !ISNAN_F(a->xv[X_WD])) { sb_s(b, "Wind "); sb_i(b, (s64)(a->xv[X_WD] + 0.5f)); sb_c(b, (char)0xb0); sb_c(b, ' '); fmt_spd(b, a->xv[X_WS]); sb_c(b, ' '); sb_s(b, spd_unit()); any = 1; }
            if (!ISNAN_F(a->xv[X_OAT])) { sb_s(b, any ? "   OAT " : "OAT "); sb_i(b, (s64)(a->xv[X_OAT] + (a->xv[X_OAT] < 0 ? -0.5f : 0.5f))); sb_c(b, (char)0xb0); sb_c(b, 'C'); }
            if (!ISNAN_F(a->xv[X_TAT])) { sb_s(b, "   TAT "); sb_i(b, (s64)(a->xv[X_TAT] + (a->xv[X_TAT] < 0 ? -0.5f : 0.5f))); sb_c(b, (char)0xb0); sb_c(b, 'C'); }
        }
        if (!ISNAN_F(a->xv[X_MAGH]) || !ISNAN_F(a->xv[X_TRUEH]) || !ISNAN_F(a->xv[X_ROLL])) {   /* where the nose points, and the bank */
            b = line_new(0, RGB(50, 55, 70)); int any = 0;
            if (!ISNAN_F(a->xv[X_MAGH])) { sb_s(b, "Heading "); sb_i(b, (s64)(a->xv[X_MAGH] + 0.5f)); sb_c(b, (char)0xb0); sb_s(b, " mag"); any = 1; }
            if (!ISNAN_F(a->xv[X_TRUEH])) { sb_s(b, any ? ", " : "Heading "); sb_i(b, (s64)(a->xv[X_TRUEH] + 0.5f)); sb_c(b, (char)0xb0); sb_s(b, " true"); any = 1; }
            if (!ISNAN_F(a->xv[X_ROLL])) { sb_s(b, any ? "   Roll " : "Roll "); sb_f(b, a->xv[X_ROLL], 1); sb_c(b, (char)0xb0); }
            if (!ISNAN_F(a->xv[X_TRATE]) && !compact) { sb_s(b, "   Turn "); sb_f(b, a->xv[X_TRATE], 2); sb_s(b, "\xb0/s"); }
        }
        b = line_new(0, RGB(50, 55, 70));
        sb_s(b, "Squawk  "); sb_s(b, a->squawk[0] ? a->squawk : "n/a");
        if (a->cat[0]) { sb_s(b, "   Category  "); sb_s(b, a->cat); }
        if (a->emergency[0] && !seq(a->emergency, "none")) { b = line_new(1, RGB(200, 0, 0)); sb_s(b, "Emergency: "); sb_s(b, a->emergency); }
        {   /* in an emergency: the nearest airports it could use, and its filed route (emergency.h) */
            char el[72]; sb_t eb;
            for (int i = 0; i < 4; i++) {
                sb_init(&eb, el, sizeof(el));
                if (!emerg_text(a, i, &eb)) break;
                b = line_new(0, RGB(170, 20, 20)); sb_s(b, el);
            }
        }
        if (a->loiter_min && !a->holding) { b = line_new(0, RGB(30, 140, 70)); sb_s(b, "Loitering: "); sb_i(b, a->loiter_min); sb_s(b, " min within "); sb_f(b, a->loiter_nm, 0); sb_s(b, " nm"); }
        { double off = off_route_nm(a); if (off > 0) { b = line_new(0, RGB(150, 110, 0)); sb_s(b, "Off its filed route by "); sb_f(b, off, 0); sb_s(b, " nm ("); sb_s(b, swim_route(a->flight)); sb_c(b, ')'); } }
        if (a->has_pos) {
            if (!compact) { b = line_new(0, RGB(50, 55, 70)); sb_s(b, "Position  "); sb_f(b, a->lat, 4); sb_s(b, ", "); sb_f(b, a->lon, 4); }
            if (have_rx) {
                b = line_new(0, RGB(50, 55, 70));
                sb_s(b, "Distance  "); fmt_dist(b, gc_dist_nm(rx_lat, rx_lon, a->lat, a->lon), 1); sb_c(b, ' '); sb_s(b, dist_unit()); sb_s(b, " at ");
                sb_i(b, (s64)(gc_bearing(rx_lat, rx_lon, a->lat, a->lon) + 0.5)); sb_c(b, (char)0xb0);
            }
        }
        {   /* a landing or take-off seen in the last 20 minutes */
            double tn = rp_on ? rp_t : json_now;
            const apev_t *e = ap_last_event(a->addr, tn);
            if (e) {
                b = line_new(0, RGB(30, 110, 60));
                sb_s(b, e->kind == 1 ? "Landed at " : e->kind == 2 ? "Took off from " : "Went around at "); sb_s(b, airports[e->ap].id);
                sb_s(b, " runway "); sb_s(b, ev_runway(e)); sb_s(b, ", "); sb_i(b, (s64)MAX(0, (tn - e->t) / 60 + 0.5)); sb_s(b, " min ago");
            }
        }
        {   /* its earlier flights here (logbook.h) */
            char hl[72]; sb_t hb;
            for (int i = 0; i < 6; i++) {
                sb_init(&hb, hl, sizeof(hl));
                if (!logbook_text(i, compact ? 2 : 4, &hb)) break;
                b = line_new(i == 0 ? 1 : 0, i == 0 ? RGB(40, 60, 110) : RGB(60, 70, 95)); sb_s(b, hl);
                if (i == 0) log_line = nlines - 1;
            }
        }
        b = line_new(0, RGB(50, 55, 70));
        sb_s(b, a->mlat ? "MLAT" : a->tisb ? "TIS-B" : seq(a->src, "mode_s") ? "Mode S" : a->src[0] == 'a' && a->src[1] == 'd' && a->src[2] == 's' && a->src[3] == 'r' ? "ADS-R" : "ADS-B");
        if (!ISNAN_F(a->xv[X_VER]) && !a->tisb && !a->mlat) { sb_s(b, " v"); sb_i(b, (s64)a->xv[X_VER]); }
        sb_s(b, "   RSSI "); sb_f(b, a->rssi, 1);
        sb_s(b, "   Seen "); sb_f(b, MAX(0, (now - a->seen_ms) / 1000), 1); sb_s(b, " s");
        if (!compact && (!ISNAN_F(a->xv[X_NIC]) || !ISNAN_F(a->xv[X_NACP]))) {   /* position integrity and accuracy */
            b = line_new(0, RGB(80, 85, 100));
            static const char *nm[7] = { "NIC", "NACp", "NACv", "SIL", "GVA", "SDA", "NICbaro" };
            static const int ix[7] = { X_NIC, X_NACP, X_NACV, X_SIL, X_GVA, X_SDA, X_NICB };
            int k2 = 0;
            for (int i = 0; i < 7; i++) if (!ISNAN_F(a->xv[ix[i]])) { if (k2++) sb_s(b, "  "); sb_s(b, nm[i]); sb_c(b, ' '); sb_i(b, (s64)a->xv[ix[i]]); }
            if (!ISNAN_F(a->xv[X_RC])) { sb_s(b, "  Rc "); sb_i(b, (s64)a->xv[X_RC]); sb_s(b, " m"); }
        }
        if (a->tisb_f[0]) { b = line_new(0, C_TISB); sb_s(b, "By TIS-B: "); sb_s(b, a->tisb_f); }
        if (a->mlat_f[0]) { b = line_new(0, RGB(80, 85, 100)); sb_s(b, "By MLAT: "); sb_s(b, a->mlat_f); }
        if (a->has_pos && !compact && !rp_on) { b = line_new(0, RGB(50, 55, 70)); sb_s(b, "Position age "); sb_f(b, MAX(0, (now - a->pos_ms) / 1000), 1); sb_s(b, " s   Messages "); sb_thou(b, (s64)a->messages); }
        {   /* the weather where it is and where it is going */
            static dstr_t ws;
            ws.n = 0; if (ws.p) ws.p[0] = 0;
            wx_lines(&ws, a, compact);
            for (const char *q = ws.p; ws.n && q && *q;) {
                b = line_new(0, RGB(120, 70, 10));
                while (*q && *q != '\n') { if (*q != 1) sb_c(b, *q); q++; }
                if (*q) q++;
            }
        }
        b = line_new(1, RGB(40, 80, 170));
        if (sheet) sb_s(b, watch_index(a) >= 0 ? "[ Watching ]  tap to stop" : "[ Watch ]  tap: alert when in range");
        else sb_s(b, watch_index(a) >= 0 ? "[ Watching ]  W or click to stop" : "[ Watch ]  W or click: alert when in range");
        watch_line = nlines - 1;
        if (sheet) { b = line_new(0, RGB(110, 115, 130)); sb_s(b, "Tap the map to close"); }
    } else {
        b = line_new(0, RGB(110, 115, 130)); sb_s(b, "Click an aircraft for details");
    }
    float w = 0, h = pad;
    for (int i = 0; i < nlines; i++) {
        int f = line_font[i] == 2 ? ft : line_font[i] == 1 ? fbd : fn;
        if (line_font[i] != (u8)-1) w = MAX(w, text_width(f, lines[i]));
        h += line_font[i] == (u8)-1 ? 6 * u : fonts[f].ascent + fonts[f].descent + 2 * u;
    }
    w = MAX(w, 230 * u);
    if (compact) w = MIN(w, V.W - 4 * pad);
    if (sheet) {   /* full width along the bottom, above the replay or weather bar; scrolls off the top if long */
        w = V.W - 4 * pad;
        top = MAX(toolbar_y1 + 8 * u + V.H * 0.12f, V.H - 40 * u - bars_h - h - pad * 0.5f);
        sheet_y0 = top;
    } else sheet_y0 = 0;
    panel(pad, top, pad + w + 2 * pad, top + h + pad * 0.5f);
    info_y1 = top + h + pad * 0.5f; info_x1 = pad + w + 2 * pad;
    float y = top + pad;
    for (int i = 0; i < nlines; i++) {
        if (i == log_line) { info_log_y0 = y - 2 * u; info_log_y1 = y + fonts[fbd].ascent + fonts[fbd].descent + 2 * u; }
        if (i == watch_line) { info_watch_y0 = y - 2 * u; info_watch_y1 = y + fonts[fbd].ascent + fonts[fbd].descent + 2 * u; }
        if (line_font[i] == (u8)-1) {
            fill_rect(FB, V.W, V.H, (int)(2 * pad), (int)(y + 2 * u), (int)(2 * pad + w), (int)(y + 2 * u + u), RGB(200, 205, 215), 1);
            y += 6 * u;
            continue;
        }
        int f = line_font[i] == 2 ? ft : line_font[i] == 1 ? fbd : fn;
        draw_text(FB, V.W, V.H, f, 2 * pad, y + fonts[f].ascent - 2 * u, lines[i], line_color[i], 1);
        y += fonts[f].ascent + fonts[f].descent + 2 * u;
    }
    if (sheet) info_y1 = toolbar_y1;   /* alerts and FIS-B details stack from the top, not under the sheet */
}

static int list_shown(void) { return show_list > 0 && !(compact && selected_addr); }
#include "sidebar.h"
#include "ui_extra.h"

/* details of the FIS-B item clicked, word-wrapped under the info panel */
/* word-wraps details text (lines split by \n, a line starting \x01 is a heading) to width tw */
enum { WRAP_N = 160, WRAP_W = 120 };
static char wrap_out[WRAP_N][WRAP_W];
static u8 wrap_bold[WRAP_N];
static int wrap_text(const char *p, float tw, int fn, int fb) {
    int n = 0;
    while (*p && n < WRAP_N) {
        int head = *p == 1;
        if (head) p++;
        const char *e = p;
        while (*e && *e != '\n') e++;
        const char *q = p;
        if (q == e) { wrap_out[n][0] = 0; wrap_bold[n++] = 0; }
        while (q < e && n < WRAP_N) {
            char line[WRAP_W]; u32 len = 0;
            const char *last_break = 0; u32 last_len = 0;
            const char *c = q;
            while (c < e && len + 1 < sizeof(line)) {
                line[len] = *c == '\t' ? ' ' : *c; line[len + 1] = 0;
                if (text_width(head ? fb : fn, line) > tw && len) break;
                if (*c == ' ') { last_break = c; last_len = len; }
                len++; c++;
            }
            if (c < e && last_break && last_break > q) { len = last_len; c = last_break + 1; }
            line[len] = 0;
            scpy(wrap_out[n], line, WRAP_W);
            wrap_bold[n++] = (u8)head;
            q = c;
        }
        p = *e ? e + 1 : e;
    }
    return n;
}

/* details of the FIS-B item clicked, word-wrapped under the info panel */
static float fp_link[4];   /* a METAR station's "Airport page" button: x0, y0, x1, y1 (x1 0: not shown) */
static int fp_link_ap = -1;
static int fp_link_at(float x, float y) { return fp_link[2] > 0 && x >= fp_link[0] && x < fp_link[2] && y >= fp_link[1] && y < fp_link[3]; }
static void fp_link_open(void) {   /* the airport's board page, in a new tab */
    if (fp_link_ap < 0 || (u32)fp_link_ap >= nairport) return;
    char t[48]; sb_t b; sb_init(&b, t, sizeof(t)); sb_s(&b, "board.html?airport="); sb_s(&b, airports[fp_link_ap].id);
    js_page(4, t, b.n);
}
static void draw_fisb_panel(void) {
    fp_link[2] = 0;
    if (!fsel && !faa_sel) return;
    static dstr_t s;
    s.n = 0;
    if (s.p) s.p[0] = 0;
    if (fsel ? !fisb_details(&s) : !faa_text(&s, faa_sel, faa_sel_idx)) { fsel = 0; faa_sel = 0; return; }
    if (!s.p) return;
    float u = V.dpr, pad = 10 * u, w = MIN(460 * u, compact ? V.W - 2 * pad : V.W * 0.6f), x0 = pad, y0 = info_y1 + 8 * u;
    float maxh = MIN(V.H - 44 * u, MIN(stats_y0, profile_y0) - 8 * u) - y0;
    if (maxh < 80 * u) return;
    int fn = font_pick(0, 12 * u), fb = font_pick(1, 12.5f * u);
    float lh = fonts[fn].ascent + fonts[fn].descent + 2 * u;
    int n = wrap_text(s.p, w - 2 * pad, fn, fb);
    /* a METAR station that is an airport: a button for its board page under the text */
    fp_link_ap = fsel == FS_AIRPORT && nairport ? airport_by_id(fsel_id) : -1;
    float bh = fp_link_ap >= 0 ? 22 * u : 0;
    int rows = MIN(n, (int)((maxh - pad - bh) / lh));
    if (rows <= 0) return;
    panel(x0, y0, x0 + w, y0 + rows * lh + pad + 4 * u + bh);
    float y = y0 + pad * 0.6f;
    for (int i = 0; i < rows; i++) {
        draw_text(FB, V.W, V.H, wrap_bold[i] ? fb : fn, x0 + pad, y + fonts[fn].ascent, wrap_out[i], wrap_bold[i] ? RGB(20, 30, 70) : RGB(35, 40, 55), 1);
        y += lh;
    }
    if (bh > 0) {
        const char *nm = "Airport page (new tab)";
        float bw = text_width(fn, nm) + 14 * u, by = y + 3 * u;
        fill_rect(FB, V.W, V.H, (int)(x0 + pad), (int)by, (int)(x0 + pad + bw), (int)(by + 17 * u), RGB(200, 140, 20), 1);
        draw_text(FB, V.W, V.H, fn, x0 + pad + 7 * u, by + 12.5f * u, nm, RGB(255, 255, 255), 1);
        fp_link[0] = x0 + pad; fp_link[1] = by; fp_link[2] = x0 + pad + bw; fp_link[3] = by + 17 * u;
    }
}

/* ---- hover tooltip: aircraft, METAR/TAF stations, PIREPs, ground stations ---- */
static u32 tip_addr;       /* aircraft under the pointer */
static int tip_on;         /* pointer over the map (not a panel, not dragging) */
static void tip_aircraft(dstr_t *s, const ac_t *a) {
    char line[160]; sb_t b;
    sb_init(&b, line, sizeof(line));
    sb_s(&b, a->flight[0] ? a->flight : a->hex);
    if (a->type[0]) { sb_s(&b, "  "); sb_s(&b, a->type); }
    if (a->reg[0] && !seq(a->reg, a->flight)) { sb_s(&b, "  "); sb_s(&b, a->reg); }
    ds_line(s, line, a->type_long[0] ? a->type_long : "");
    if (!a->type_long[0]) { s->n--; s->p[s->n] = 0; }
    sb_init(&b, line, sizeof(line));
    fmt_alt(&b, a); if (a->has_alt && !a->ground) { sb_c(&b, ' '); sb_s(&b, alt_unit()); }
    if (a->has_rate && !a->ground && (a->rate >= 100 || a->rate <= -100)) { sb_s(&b, "   "); fmt_vs(&b, a->rate, 0); }
    ds_line(s, 0, line);
    sb_init(&b, line, sizeof(line));
    if (a->has_gs) { fmt_spd(&b, a->gs); sb_c(&b, ' '); sb_s(&b, spd_unit()); }
    if (a->has_track) { if (b.n) sb_s(&b, "   "); sb_s(&b, "track "); sb_i(&b, (s64)(a->track + 0.5f)); sb_c(&b, (char)0xb0); }
    if (a->squawk[0]) { if (b.n) sb_s(&b, "   "); sb_s(&b, "squawk "); sb_s(&b, a->squawk); }
    if (b.n) ds_line(s, 0, line);
    const char *rt = route_of(a);
    if (rt && rt[0]) { sb_init(&b, line, sizeof(line)); sb_s(&b, "Route "); sb_s(&b, rt); ds_line(s, 0, line); }
    sb_init(&b, line, sizeof(line));
    sb_s(&b, a->mlat ? "MLAT" : a->tisb ? "TIS-B" : seq(a->src, "mode_s") ? "Mode S" : "ADS-B");
    if (a->has_pos && have_rx) { sb_s(&b, "   "); fmt_dist(&b, gc_dist_nm(rx_lat, rx_lon, a->lat, a->lon), 1); sb_c(&b, ' '); sb_s(&b, dist_unit()); sb_s(&b, " from receiver"); }
    ds_line(s, 0, line);
    if (a->emergency[0] && !seq(a->emergency, "none")) { sb_init(&b, line, sizeof(line)); sb_s(&b, "Emergency: "); sb_s(&b, a->emergency); ds_line(s, 0, line); }
    if (watch_index(a) >= 0) ds_line(s, 0, "On your watch list");
    { u32 iv = interest_bits(a); if (iv && interest_on) { sb_init(&b, line, sizeof(line)); sb_s(&b, "Interesting: "); interest_text(&b, iv); ds_line(s, 0, line); } }
    wx_lines(s, a, 1);
    if (touch_input) ds_line(s, 0, "Tap again for details");
}
static int tip_pin;        /* touch: a tap shows the tooltip of what was tapped; a second tap opens it */
static void draw_tooltip(void) {
    if (!tip_on || cursor_x < 0) return;   /* pointer down clears tip_on */
    static dstr_t s;
    s.n = 0;
    if (s.p) s.p[0] = 0;
    float u = V.dpr;
    ac_t *a = tip_addr && tip_addr != selected_addr ? ac_find(tip_addr) : 0;
    if (a && tip_pin && a->drawn) { cursor_x = a->sx; cursor_y = a->sy; }   /* a touch preview follows the aircraft */
    if (a && (!a->drawn || fabs_(a->sx - cursor_x) > 28 * u || fabs_(a->sy - cursor_y) > 28 * u)) a = 0;   /* it moved away */
    if (a) tip_aircraft(&s, a);
    else if (tip_addr || !(fisb_tip(&s) || faa_tip(&s))) return;
    if (!s.p || !s.n) return;
    int fn = font_pick(0, 11.5f * u), fb = font_pick(1, 12 * u);
    float pad = 8 * u, w = MIN(380 * u, V.W - 20 * u), lh = fonts[fn].ascent + fonts[fn].descent + 1.5f * u;
    int n = wrap_text(s.p, w - 2 * pad, fn, fb), rows = MIN(n, 14);
    float tw = 0;
    for (int i = 0; i < rows; i++) tw = MAX(tw, text_width(wrap_bold[i] ? fb : fn, wrap_out[i]));
    w = tw + 2 * pad;
    float h = rows * lh + pad * 1.2f + (n > rows ? lh : 0);
    float x0 = (float)cursor_x + 16 * u, y0 = (float)cursor_y + 18 * u;
    if (x0 + w > V.W - 4 * u) x0 = (float)cursor_x - 12 * u - w;
    if (y0 + h > V.H - 4 * u) y0 = (float)cursor_y - 12 * u - h;
    x0 = MAX(x0, 4 * u); y0 = MAX(y0, 4 * u);
    panel(x0, y0, x0 + w, y0 + h);
    float y = y0 + pad * 0.6f;
    for (int i = 0; i < rows; i++) {
        draw_text(FB, V.W, V.H, wrap_bold[i] ? fb : fn, x0 + pad, y + fonts[fn].ascent, wrap_out[i], wrap_bold[i] ? RGB(20, 30, 70) : RGB(35, 40, 55), 1);
        y += lh;
    }
    if (n > rows) draw_text(FB, V.W, V.H, fn, x0 + pad, y + fonts[fn].ascent, "... click for the rest", RGB(110, 115, 130), 1);
}

static void draw_scale_bar(void) {
    float u = V.dpr;
    /* nm per device pixel at the view centre latitude */
    double lat = merc_lat(V.cy);
    double nm_px = (40075.016686 / 1.852) * cos_(lat * PI / 180) / V.scale;
    double d_px = dist_conv(nm_px);   /* display distance unit per pixel */
    double target = 120 * u * d_px;
    int feet = target < 0.1;   /* street level: label in feet, or metres for km */
    double small = unit_dist == 1 ? 1000 : unit_dist == 2 ? 5280 : 6076.12;
    double unit_px = feet ? d_px * small : d_px;
    if (feet) target *= small;
    double step = 0.1;
    while (step * 10 <= target) step *= 10;
    double nice = target >= step * 5 ? step * 5 : target >= step * 2 ? step * 2 : step;
    float len = (float)(nice / unit_px), x0 = 12 * u, y0 = V.H - 14 * u;
    int f = font_pick(0, 11 * u);
    acc_rect(&ACC, x0, y0 - 1.5f * u, x0 + len, y0 + 1.5f * u);
    acc_rect(&ACC, x0, y0 - 6 * u, x0 + 1.5f * u, y0 + 1.5f * u);
    acc_rect(&ACC, x0 + len - 1.5f * u, y0 - 6 * u, x0 + len, y0 + 1.5f * u);
    acc_fill(&ACC, FB, INK, 1);
    char t[24]; sb_t b; sb_init(&b, t, sizeof(t));
    if (nice < 1) sb_f(&b, nice, 1); else sb_thou(&b, (s64)(nice + 0.5));
    sb_c(&b, ' '); sb_s(&b, feet ? (unit_dist == 1 ? "m" : "ft") : dist_unit());
    draw_text_halo(FB, V.W, V.H, f, x0 + len + 6 * u, y0 + 3 * u, t, INK, HALO, 1.3f * u);
}

static void draw_legend(void) {
    float u = V.dpr, w = 260 * u, h = 8 * u;
    float x0 = (V.W - w) / 2, y0 = V.H - 26 * u;
    if (x0 < 160 * u) return;
    for (int i = 0; i < (int)w; i++) {
        float alt = 45000.0f * i / w;
        fill_rect(FB, V.W, V.H, (int)x0 + i, (int)y0, (int)x0 + i + 1, (int)(y0 + h), alt_color(alt), 1);
    }
    int f = font_pick(0, 11 * u);
    static const int ticks[] = { 0, 10000, 20000, 30000, 40000 };
    for (int k = 0; k < 5; k++) {
        char t[16]; sb_t b; sb_init(&b, t, sizeof(t));
        if (ticks[k]) { sb_i(&b, ticks[k] / 1000); sb_s(&b, "k"); } else sb_s(&b, "0 ft");
        float x = x0 + w * ticks[k] / 45000.0f, tw = text_width(f, t);
        draw_text_halo(FB, V.W, V.H, f, x - (k ? tw / 2 : 0), y0 + h + fonts[f].ascent + 2 * u, t, INK, HALO, 1.2f * u);
    }
    /* outline key: which colour marks which source */
    static const char *src_names[] = { "ADS-B / other", "TIS-B" };
    u32 src_cols[] = { RGB(0, 0, 0), C_TISB };
    float lx = x0 + w + 18 * u, ly = y0 + h / 2;
    for (int k = 0; k < 2; k++) {
        float tw = text_width(f, src_names[k]);
        if (lx + 14 * u + tw > V.W - 10 * u) break;
        float r = 5 * u, sw = k ? 2.6f * u : 1.6f * u;
        acc_rect(&ACC, lx, ly - r, lx + 2 * r, ly + r);
        acc_fill(&ACC, FB, src_cols[k], 1);
        acc_rect(&ACC, lx + sw, ly - r + sw, lx + 2 * r - sw, ly + r - sw);
        acc_fill(&ACC, FB, alt_color(10000), 1);
        draw_text_halo(FB, V.W, V.H, f, lx + 2 * r + 4 * u, ly + fonts[f].ascent / 2.0f - u, src_names[k], INK, HALO, 1.2f * u);
        lx += 2 * r + 4 * u + tw + 14 * u;
    }    if ((map_layers & ML_BANDS) && have_rx) {   /* range by altitude band: which line is which, left of the colours */
        static const char *bn[3] = { "<10k", "10-25k", ">25k" };
        float rx = x0 - 18 * u;
        for (int k = 2; k >= 0; k--) {
            float tw = text_width(f, bn[k]);
            rx -= tw + 22 * u;
            if (rx < 150 * u) break;
            fill_rect(FB, V.W, V.H, (int)rx, (int)(ly - u), (int)(rx + 14 * u), (int)(ly + u), band_col[k], 1);
            draw_text_halo(FB, V.W, V.H, f, rx + 17 * u, ly + fonts[f].ascent / 2.0f - u, bn[k], INK, HALO, 1.2f * u);
        }
        if (rx >= 150 * u) { float tw = text_width(f, "Range"); draw_text_halo(FB, V.W, V.H, f, rx - tw - 6 * u, ly + fonts[f].ascent / 2.0f - u, "Range", INK, HALO, 1.2f * u); }
    }
}

static void draw_footer(void) {
    float u = V.dpr;
    int f = font_pick(0, 11 * u);
    char t[160]; sb_t b; sb_init(&b, t, sizeof(t));
    if (cursor_x >= 0) {
        double mx = V.vx0 + cursor_x / V.scale, my = V.vy0 + cursor_y / V.scale;
        sb_f(&b, merc_lat(my), 4); sb_s(&b, ", "); sb_f(&b, merc_lon(mx), 4); sb_s(&b, "   ");
    }
    sb_s(&b, osm_used ? "Map data: OpenStreetMap contributors, OpenMapTiles, Natural Earth" : "Map data: Natural Earth");
    if (relief_used) sb_s(&b, ", terrain: Mapzen");
    float tw = text_width(f, t);
    if (tw > V.W - 20 * u) {   /* a phone: the short form */
        sb_init(&b, t, sizeof(t));
        sb_s(&b, osm_used ? "\xa9 OpenStreetMap contributors, OpenMapTiles, NE" : "Natural Earth");
        if (relief_used) sb_s(&b, ", Mapzen");
        f = font_pick(0, 9.5f * u); tw = text_width(f, t);
    }
    draw_text_halo(FB, V.W, V.H, f, V.W - tw - 10 * u, V.H - 8 * u, t, INK, HALO, 1.3f * u);
}

/* F2: every icon shape on a grid, for checking the converter */
static int icon_sheet;
static void draw_icon_sheet(void) {
    fill_rect(FB, V.W, V.H, 0, 0, V.W, V.H, RGB(245, 245, 245), 1);
    float cell = 64 * V.dpr;
    int cols = MAX(1, (int)(V.W / cell)), f = font_pick(0, 11 * V.dpr);
    static ac_t dummy;
    for (int i = 0; i < ICON_COUNT; i++) {
        float x = (i % cols + 0.5f) * cell, y = (i / cols + 0.45f) * cell;
        dummy.shape = (u8)i; dummy.shape_scale = 1; dummy.has_track = 1; dummy.track = 0;
        draw_icon(&dummy, x, y, alt_color(8000 + 1000.0f * (i % 30)), RGB(0, 0, 0), 1);
        char t[8]; sb_t b; sb_init(&b, t, sizeof(t)); sb_i(&b, i);
        draw_text(FB, V.W, V.H, f, x - cell * 0.45f, y + cell * 0.5f, t, RGB(90, 90, 90), 1);
    }
}

/* dark mode for the panels: each pixel once, where panels overlap too */
static void dark_rects(void) {
    if (!nui) return;
    int ymin = V.H, ymax = 0;
    for (int i = 0; i < nui; i++) { ymin = MIN(ymin, (int)ui_rects[i][1]); ymax = MAX(ymax, (int)ui_rects[i][3] + 1); }
    ymin = MAX(ymin, 0); ymax = MIN(ymax, V.H);
    for (int y = ymin; y < ymax; y++) {
        int xs[48][2], n = 0;
        for (int i = 0; i < nui; i++) {
            if (y < (int)ui_rects[i][1] || y >= (int)ui_rects[i][3] + 1) continue;
            int a = (int)ui_rects[i][0], b = (int)ui_rects[i][2] + 1, k = n++;
            while (k > 0 && xs[k - 1][0] > a) { xs[k][0] = xs[k - 1][0]; xs[k][1] = xs[k - 1][1]; k--; }
            xs[k][0] = a; xs[k][1] = b;
        }
        for (int i = 0; i < n;) {   /* sorted by start: merge and recolour each run once */
            int a = xs[i][0], b = xs[i][1];
            for (i++; i < n && xs[i][0] <= b; i++) b = MAX(b, xs[i][1]);
            dark_rect(FB, a, y, b, y + 1);
        }
    }
}

/* the weather loop: play/pause, a dot for each frame, the frame's time */
static float pl_x0, pl_y0, pl_x1, pl_y1, pl_tx0, pl_tx1;
static void draw_player(void) {
    pl_x1 = 0;
    if (!grids_shown() || rp_on) return;
    float u = V.dpr, right = show_list > 0 && sb_x0 > 460 * u ? sb_x0 : V.W, w = MIN(430 * u, right - 20 * u), h = 30 * u;
    pl_x0 = (right - w) / 2; pl_x1 = pl_x0 + w; pl_y1 = V.H - 42 * u; pl_y0 = pl_y1 - h;
    panel(pl_x0, pl_y0, pl_x1, pl_y1);
    float cy = (pl_y0 + pl_y1) / 2, bx = pl_x0 + 12 * u;
    u32 blue = RGB(40, 80, 170);
    if (fplaying) {
        fill_rect(FB, V.W, V.H, (int)bx, (int)(cy - 6 * u), (int)(bx + 4 * u), (int)(cy + 6 * u), blue, 1);
        fill_rect(FB, V.W, V.H, (int)(bx + 8 * u), (int)(cy - 6 * u), (int)(bx + 12 * u), (int)(cy + 6 * u), blue, 1);
    } else {
        float tri[6] = { bx, cy - 7 * u, bx + 12 * u, cy, bx, cy + 7 * u };
        acc_poly(&ACC, tri, 3); acc_fill(&ACC, FB, blue, 1);
    }
    int f = font_pick(0, 12 * u);
    pl_tx0 = pl_x0 + 40 * u; pl_tx1 = pl_x1 - 150 * u;
    fill_rect(FB, V.W, V.H, (int)pl_tx0, (int)(cy - 1 * u), (int)pl_tx1, (int)(cy + 1 * u), RGB(170, 175, 190), 1);
    int cur = fframe < 0 ? ftimes_n - 1 : fframe, lf = loop_first(), ln = ftimes_n - lf;
    if (cur < lf) cur = lf;
    for (int i = lf; i < ftimes_n; i++) {
        float x = pl_tx0 + (pl_tx1 - pl_tx0) * (i - lf) / MAX(ln - 1, 1), r = i == cur ? 5.5f * u : 3 * u;
        acc_disc(&ACC, x, cy, r, 16); acc_fill(&ACC, FB, i == cur ? blue : RGB(120, 130, 160), 1);
    }
    char t[40]; sb_t b; sb_init(&b, t, sizeof(t));
    if (fframe < 0) sb_s(&b, "Live ");
    fmt_utc(&b, ftimes[cur], 0);
    sb_s(&b, "  "); sb_i(&b, cur - lf + 1); sb_c(&b, '/'); sb_i(&b, ln);
    draw_text(FB, V.W, V.H, f, pl_tx1 + 14 * u, cy + fonts[f].ascent / 2.0f - u, t, RGB(30, 35, 55), 1);
}
static int player_inside(float x, float y) { return pl_x1 > 0 && x >= pl_x0 && x < pl_x1 && y >= pl_y0 && y < pl_y1; }
static void player_toggle(void) {
    if (ftimes_n < 2) return;
    fplaying = !fplaying;
    if (fplaying) { fplay_ms = now_ms; frame_select(loop_first()); }
}
static void player_click(float x) {
    if (x < pl_tx0 - 6 * V.dpr) { player_toggle(); return; }
    int lf = loop_first();
    float k = (x - pl_tx0) / (pl_tx1 - pl_tx0) * (ftimes_n - 1 - lf);
    fplaying = 0;
    frame_select(CLAMP(lf + (int)(k + 0.5f), lf, ftimes_n - 1));
}

static void render_overlay(void) {
    copy_bytes(FB, BASE, (u32)V.W * (u32)V.H * 4);
    if (icon_sheet) { draw_icon_sheet(); last_overlay_ms = now_ms; return; }
    view_begin();   /* the replay's aircraft while it is on */
    faa_draw();
    filed_draw();
    emerg_draw();
    draw_aggregator(now_ms);
    draw_tracks(now_ms);
    draw_surface(now_ms);
    draw_aircraft(now_ms);
    nui = 0;
    bars_h = compact && (rp_on || grids_shown()) ? 42 * V.dpr : 0;
    if (compact && show_options) { info_y1 = toolbar_y1; info_x1 = 0; info_watch_y1 = info_log_y1 = 0; }   /* a phone: Options covers it */
    else if (!embed) draw_info(now_ms);
    if (!embed) {
        info_y1 = draw_alerts(info_y1);
        draw_stats(now_ms);
        draw_profile();
        draw_fisb_panel();
        draw_sidebar(now_ms);
        draw_options();
        draw_board();
    }
    draw_buttons();
    if (!embed) {
        draw_search();
        draw_player();
        draw_replay_bar();
    }
    draw_tooltip();
    if (dark_map) {
        dark_rects();
        sidebar_chips(now_ms);   /* altitude colours stay true */
    }
    draw_scale_bar();
    if (!embed) draw_legend();
    draw_footer();
    view_end();
    last_overlay_ms = now_ms;
}

/* ---- navigation ---------------------------------------------------------- */
static void zoom_at(double dz, double px, double py) {
    double wx = V.vx0 + px / V.scale, wy = V.vy0 + py / V.scale;
    V.z += dz;
    view_update();
    V.cx = wx - (px - V.W / 2.0) / V.scale;
    V.cy = wy - (py - V.H / 2.0) / V.scale;
    view_update();
    base_dirty = 1;
}

static void pan_by(double dx, double dy) {
    V.cx -= dx / V.scale;
    V.cy -= dy / V.scale;
    view_update();
    base_dirty = 1;
}

/* the receiver in the middle of the part of the map the list leaves free */
static void go_home(void) {
    if (have_rx) { V.cx = merc_x(rx_lon); V.cy = merc_y(rx_lat); V.z = 7; }
    else { V.cx = merc_x(-97); V.cy = merc_y(39); V.z = 4; }
    view_update();
    if (list_shown() && FB) {
        sidebar_layout();
        if (compact) V.cy += (V.H / 2.0 - sb_y0 / 2.0) / V.scale;
        else if (sb_x0 > 200 * V.dpr) V.cx += (V.W / 2.0 - sb_x0 / 2.0) / V.scale;
        view_update();
    }
    base_dirty = 1;
}

static void press_button(int id) {
    switch (id) {
    case B_ZOOM_IN: zoom_at(1, V.W / 2.0, V.H / 2.0); break;
    case B_ZOOM_OUT: zoom_at(-1, V.W / 2.0, V.H / 2.0); break;
    case B_LABELS: show_labels = !labels_on(); settings_save(); break;
    case B_TRAILS: show_all_trails = !show_all_trails; settings_save(); break;
    case B_TISB: hide_tisb = !hide_tisb; settings_save(); break;
    case B_LIST: show_list = show_list <= 0; hover_row = -1; settings_save(); break;
    case B_OPTIONS: show_options = !show_options; hover_opt = -1; op_scroll = 0; if (show_options) show_board = 0; break;
    case B_AIRPORTS: show_board = !show_board; bd_scroll = 0; if (show_board) show_options = 0; break;
    case B_FIND: if (search_open) search_close(); else search_open = 1; break;
    case B_REPLAY: rp_toggle(now_ms); break;
    case B_STATS: show_stats = !show_stats; settings_save(); break;
    case B_HOME: go_home(); break;
    case B_CLASSIC: js_open(classic_url, slen(classic_url)); break;
    }
    overlay_dirty = 1;
}

/* ---- pointer input (mouse, pen and touch) ---------------------------------- */
typedef struct { int id, active; double x, y, sx, sy; } ptr_t;
static ptr_t ptrs[2];
static double pinch_d, last_click_ms, last_click_x, last_click_y;
static u32 cur_cursor = 99;

static void set_cursor(u32 c) { if (c != cur_cursor) { cur_cursor = c; js_cursor(c); } }

static ptr_t *ptr_find(int id) {
    for (int i = 0; i < 2; i++) if (ptrs[i].active && ptrs[i].id == id) return &ptrs[i];
    return 0;
}
static int ptr_count(void) { return ptrs[0].active + ptrs[1].active; }
static double ptr_dist(void) {
    double dx = ptrs[0].x - ptrs[1].x, dy = ptrs[0].y - ptrs[1].y;
    return sqrt_(dx * dx + dy * dy);
}

static int key_(int code, int ch);
static void click(double x, double y) {
    int b = button_at((float)x, (float)y);
    if (b) { press_button(b); return; }
    if (fp_link_at((float)x, (float)y)) { fp_link_open(); return; }
    if (options_inside((float)x, (float)y)) { options_click((float)x, (float)y); return; }
    if (search_inside((float)x, (float)y)) { search_click((float)x); overlay_dirty = 1; return; }
    if (replay_inside((float)x, (float)y)) { replay_press((float)x, 0); overlay_dirty = 1; return; }
    if (player_inside((float)x, (float)y)) { player_click((float)x); return; }
    if (board_inside((float)x, (float)y)) { board_click((float)x, (float)y); overlay_dirty = 1; return; }
    if (show_options) { show_options = 0; overlay_dirty = 1; }   /* click outside closes it */
    if (stats_inside((float)x, (float)y)) { stats_click((float)x, (float)y); overlay_dirty = 1; return; }
    if (profile_inside((float)x, (float)y)) { if (x >= pf_cx0 && x <= pf_cx1) profile_seek((float)x); overlay_dirty = 1; return; }
    if (alerts_inside((float)x, (float)y)) { alerts_click((float)y); overlay_dirty = 1; return; }
    if (info_watch_y1 > 0 && x < info_x1 && y >= info_watch_y0 && y < info_watch_y1) { key_(87, 0); return; }
    if (info_log_y1 > 0 && x < info_x1 && y >= info_log_y0 && y < info_log_y1) { logbook_open(); return; }
    if (sheet_y0 > 0 && selected_addr && y >= sheet_y0 && y < V.H - 30 * V.dpr - bars_h) return;   /* on the details sheet */
    if (sb_inside((float)x, (float)y)) { sidebar_click((float)x, (float)y); return; }
    if (now_ms - last_click_ms < 350 && fabs_(x - last_click_x) < 12 * V.dpr && fabs_(y - last_click_y) < 12 * V.dpr) {
        zoom_at(1, x, y);
        last_click_ms = 0;
        return;
    }
    last_click_ms = now_ms; last_click_x = x; last_click_y = y;
    {   /* a group of aircraft: zoom in on it */
        int ch = cluster_hit((float)x, (float)y);
        if (ch) { zoom_at(2, clus[ch - 1].x, clus[ch - 1].y); last_click_ms = 0; return; }
    }
    ac_t *a = ac_hit((float)x, (float)y);
    if (touch_input) {   /* tap preview: the first tap shows the tooltip, a second tap on it selects */
        int was = tip_pin;
        u32 prev = tip_addr, pk = fhov_key; int pkind = fhov_kind; char pid[8]; scpy(pid, fhov_id, sizeof(pid));
        tip_pin = 0; tip_on = 0; tip_addr = 0; fhov_kind = 0;
        if (a && a->addr != selected_addr && !(was && prev == a->addr)) {
            tip_pin = 1; tip_on = 1; tip_addr = a->addr; cursor_x = a->sx; cursor_y = a->sy;
            overlay_dirty = 1; last_click_ms = 0;
            return;
        }
        if (!a && fisb_hit((float)x, (float)y, 2) == 1 && !(was && !prev && fhov_kind == pkind && fhov_key == pk && seq(fhov_id, pid))) {
            tip_pin = 1; tip_on = 1; cursor_x = x; cursor_y = y;
            overlay_dirty = 1; last_click_ms = 0;
            return;
        }
        fhov_kind = 0;
    }
    selected_addr = a ? a->addr : 0;
    fsel = 0; faa_sel = 0;
    /* a FIS-B point first, then a TFR or a delay badge (faa.h), then FIS-B areas: as the tooltip */
    if (!a && (fisb_hit((float)x, (float)y, 0) == 1 || !faa_click(x, y))) fisb_hit((float)x, (float)y, 1);
    overlay_dirty = 1;
}

static void hover(double x, double y) {
    if (touch_input) return;   /* no hover on touch screens: taps preview instead */
    int b = button_at((float)x, (float)y);
    if (b != hover_button) { hover_button = b; overlay_dirty = 1; }
    int ho = options_inside((float)x, (float)y) ? options_row_at((float)x, (float)y) : -1;
    int in_list = !b && ho < 0 && !options_inside((float)x, (float)y) && sb_inside((float)x, (float)y);
    int hr = in_list ? sidebar_row_at((float)y) : -1;
    if (ho != hover_opt || hr != hover_row) { hover_opt = ho; hover_row = hr; overlay_dirty = 1; }
    tip_on = 0; tip_addr = 0;
    if (fp_link_at((float)x, (float)y)) { set_cursor(1); return; }
    if (options_inside((float)x, (float)y)) { set_cursor(ho >= 0 ? 1 : 0); return; }
    if (player_inside((float)x, (float)y) || replay_inside((float)x, (float)y) || search_inside((float)x, (float)y)
        || alerts_inside((float)x, (float)y) || board_inside((float)x, (float)y) || profile_inside((float)x, (float)y)) { set_cursor(1); return; }
    if (stats_inside((float)x, (float)y)) { set_cursor(y < st_tab_y1 && x >= st_tab_x0 && x < st_tab_x1 ? 1 : 0); return; }
    if (info_watch_y1 > 0 && x < info_x1 && y >= info_watch_y0 && y < info_watch_y1) { set_cursor(1); return; }
    if (info_log_y1 > 0 && x < info_x1 && y >= info_log_y0 && y < info_log_y1) { set_cursor(1); return; }
    if (in_list) { set_cursor(hr >= 0 || (float)y < sb_head_y1 ? 1 : 0); return; }
    ac_t *ha = b ? 0 : ac_hit((float)x, (float)y);
    int hf = b || ha ? 0 : fisb_hit((float)x, (float)y, 2);
    tip_on = !b && !(dragging && moved) && !panel_at((float)x, (float)y);
    tip_addr = ha ? ha->addr : 0;
    set_cursor(dragging && moved ? 2 : (b || ha || hf == 1) ? 1 : 0);
}

/* kind: 0 down, 1 move, 2 up, 3 cancel, 4 leave; touch: 1 for a finger */
static int drag_opts;
static void pointer_(int kind, int id, double x, double y, int touch) {
    ptr_t *p = ptr_find(id);
    if (kind == 4) { cursor_x = -1; tip_on = 0; overlay_dirty = 1; return; }
    if (kind == 0) touch_input = touch;
    else if (kind == 1 && !p && !touch) touch_input = 0;   /* a mouse moving again */
    if (rb_drag) {   /* scrubbing the replay */
        if (kind == 1) { replay_seek((float)x); overlay_dirty = 1; return; }
        if (kind == 2 || kind == 3) { rb_drag = 0; if (p) p->active = 0; return; }
    }
    if (pf_drag) {   /* scrubbing along the flight profile */
        if (kind == 1) { profile_seek((float)x); overlay_dirty = 1; return; }
        if (kind == 2 || kind == 3) { pf_drag = 0; if (p) p->active = 0; return; }
    }
    if (kind == 0 && !ptr_count() && profile_inside((float)x, (float)y) && x >= pf_cx0 && x <= pf_cx1) {
        pf_drag = 1; profile_seek((float)x);
        for (int i = 0; i < 2; i++) if (!ptrs[i].active) { ptrs[i].active = 1; ptrs[i].id = id; break; }
        overlay_dirty = 1;
        return;
    }
    if (kind == 0 && !ptr_count() && replay_inside((float)x, (float)y)) {
        replay_press((float)x, 1);
        if (rb_drag) {
            for (int i = 0; i < 2; i++) if (!ptrs[i].active) { ptrs[i].active = 1; ptrs[i].id = id; break; }
            overlay_dirty = 1;
            return;
        }
    }
    if (kind == 0) {
        if (!p) {
            for (int i = 0; i < 2; i++) if (!ptrs[i].active) { p = &ptrs[i]; break; }
            if (!p) return;
            p->active = 1; p->id = id;
        }
        p->x = p->sx = x; p->y = p->sy = y;
        tip_on = 0;
        if (ptr_count() == 1 && !button_at((float)x, (float)y)
            && (options_inside((float)x, (float)y) || sb_inside((float)x, (float)y) || board_inside((float)x, (float)y))) {
            list_dragging = 1; list_drag_y = y; moved = 0; dragging = 0;
            drag_opts = options_inside((float)x, (float)y) ? 1 : board_inside((float)x, (float)y) ? 2 : 0;
            return;
        }
        if (list_dragging) return;
        if (ptr_count() == 2) { pinching = 1; pinch_d = ptr_dist(); moved = 1; }
        else { dragging = 1; moved = 0; }
        return;
    }
    if (kind == 1) {
        cursor_x = x; cursor_y = y;
        overlay_dirty = 1;
        if (!p) { hover(x, y); return; }
        if (list_dragging) {   /* drag the list (touch scrolling) */
            if (!moved && fabs_(y - p->sy) > 6 * V.dpr) moved = 1;
            if (moved && drag_opts == 1) { op_scroll = CLAMP(op_scroll + (float)(list_drag_y - y), 0, op_scroll_max); list_drag_y = y; }
            else if (moved && drag_opts == 2) { bd_scroll = CLAMP(bd_scroll + (float)(list_drag_y - y), 0, bd_scroll_max); list_drag_y = y; }
            else if (moved && sb_row_h > 0) {
                int rows = (int)((list_drag_y - y) / sb_row_h);
                if (rows) { sidebar_scroll(rows); list_drag_y -= rows * sb_row_h; }
            }
            p->x = x; p->y = y;
            return;
        }
        double dx = x - p->x, dy = y - p->y;
        p->x = x; p->y = y;
        if (pinching && ptr_count() == 2) {
            double d = ptr_dist();
            if (pinch_d > 0 && d > 0) {
                double mx = (ptrs[0].x + ptrs[1].x) / 2, my = (ptrs[0].y + ptrs[1].y) / 2;
                pan_by(dx / 2, dy / 2);
                zoom_at(log_(d / pinch_d) / 0.69314718055994531, mx, my);
            }
            pinch_d = d;
            return;
        }
        if (dragging) {
            if (!moved && fabs_(x - p->sx) + fabs_(y - p->sy) > 4 * V.dpr) moved = 1;
            if (moved) { pan_by(dx, dy); set_cursor(2); }
        }
        return;
    }
    if (kind == 2 || kind == 3) {
        if (!p) return;
        if (list_dragging) {
            p->active = 0;
            list_dragging = 0;
            if (kind == 2 && !moved) click(x, y);
            hover(x, y);
            return;
        }
        int was_click = kind == 2 && dragging && !moved && !pinching;
        p->active = 0;
        if (!ptr_count()) { dragging = 0; pinching = 0; }
        else if (pinching) { pinching = 0; dragging = 1; moved = 1; }
        if (was_click) click(x, y);
        hover(x, y);
    }
}

EXPORT(pointer)
void pointer(int kind, int id, double x, double y, int touch) { view_begin(); pointer_(kind, id, x, y, touch); view_end(); }

EXPORT(wheel)
void wheel(double x, double y, double dy) {
    if (options_inside((float)x, (float)y)) { op_scroll = CLAMP(op_scroll + (float)dy * V.dpr * 0.6f, 0, op_scroll_max); overlay_dirty = 1; return; }
    if (sb_inside((float)x, (float)y)) { sidebar_scroll(dy > 0 ? 3 : dy < 0 ? -3 : 0); return; }
    if (board_inside((float)x, (float)y)) { bd_scroll = CLAMP(bd_scroll + (float)dy * V.dpr * 0.6f, 0, bd_scroll_max); overlay_dirty = 1; return; }
    zoom_at(CLAMP(-dy / 300.0, -1.0, 1.0), x, y);
}

/* DOM keyCode values; ch: the character typed (0 for other keys). 1: used (no browser default) */
static int key_(int code, int ch) {
    double step = 80 * V.dpr;
    if (search_open && search_key(code, ch)) { overlay_dirty = 1; return 1; }
    if (show_board && !search_open && board_key(code, ch)) { overlay_dirty = 1; return 1; }
    switch (code) {
    case 187: case 107: case 61: zoom_at(1, V.W / 2.0, V.H / 2.0); break;   /* + = */
    case 189: case 109: case 173: zoom_at(-1, V.W / 2.0, V.H / 2.0); break; /* - */
    case 37: pan_by(step, 0); break;
    case 39: pan_by(-step, 0); break;
    case 38: pan_by(0, step); break;
    case 40: pan_by(0, -step); break;
    case 76: press_button(B_LABELS); break;   /* L */
    case 84: press_button(B_TRAILS); break;   /* T */
    case 66: press_button(B_TISB); break;     /* B: show/hide TIS-B */
    case 72: press_button(B_HOME); break;     /* H */
    case 65: press_button(B_LIST); break;     /* A: aircraft list */
    case 79: press_button(B_OPTIONS); break;  /* O: options */
    case 80:   /* P: play the weather loop, or the replay */
        if (rp_on) { double t0, t1; rp_range(&t0, &t1); if (!rp_playing && rp_t >= t1 - 1) rp_t = t0; rp_playing = !rp_playing; rp_tick_ms = now_ms; }
        else if (grids_shown()) player_toggle();
        break;
    case 82: press_button(B_REPLAY); break;   /* R: traffic replay */
    case 83: press_button(B_STATS); break;    /* S: statistics */
    case 68: press_button(B_AIRPORTS); break; /* D: arrivals and departures */
    case 70: case 191: press_button(B_FIND); overlay_dirty = 1; return 1;   /* F or /: find */
    case 87: {                                /* W: watch the selected aircraft, or stop */
        ac_t *a = selected_addr ? ac_find(selected_addr) : 0;
        if (!a) break;
        int w = watch_index(a);
        if (w >= 0) { while ((w = watch_index(a)) >= 0) watch_remove(w); }
        else watch_add(a->reg[0] ? a->reg : a->flight[0] ? a->flight : (a->hex[0] == '~' ? a->hex + 1 : a->hex));
        settings_save();
        break;
    }
    case 33: sidebar_scroll(-sb_visible_rows); break;   /* Page Up / Down: the list */
    case 34: sidebar_scroll(sb_visible_rows); break;
    case 27: if (show_options) show_options = 0; else if (show_board) show_board = 0; else if (rp_on) { rp_on = 0; rp_playing = 0; } else { selected_addr = 0; fsel = 0; faa_sel = 0; } break;   /* Esc */
    case 113: icon_sheet = !icon_sheet; break;  /* F2 */
    case 78: {                                  /* N: nearest to the centre */
        ac_t *best = 0; float bd = 1e30f;
        for (int i = 0; i < nac; i++) {
            if (!acs[i].drawn) continue;
            float dx = acs[i].sx - V.W / 2.0f, dy = acs[i].sy - V.H / 2.0f;
            if (dx * dx + dy * dy < bd) { bd = dx * dx + dy * dy; best = &acs[i]; }
        }
        if (best) selected_addr = best->addr;
        break;
    }
    default: return 0;
    }
    overlay_dirty = 1;
    return 1;
}
EXPORT(key)
int key(int code, int ch) { view_begin(); int r = key_(code, ch); view_end(); return r; }

/* ---- fetch plumbing ------------------------------------------------------ */
EXPORT(alloc)
void *alloc(u32 n) { return xmalloc(n ? n : 1); }

EXPORT(fetched)
void fetched(u32 id, char *buf, u32 len, int status) {
    u32 kind = (id >> 24) & 0x7f, idx = id & 0xffffff;
    int ok = status >= 200 && status < 300 && buf;
    switch (kind) {
    case F_AIRCRAFT:
        ac_inflight = 0;
        if (ok) {
            aircraft_update(buf, len, now_ms); fetch_errors = 0; overlay_dirty = 1;
            for (int i = 0; i < nac; i++) {   /* replay.h: keep the positions */
                ac_t *a = &acs[i];
                if (a->has_pos && now_ms - a->pos_ms < 30000 && json_now > 0)
                    rp_add(a->addr, a->hex, a->flight, a->type, json_now - (now_ms - a->pos_ms) / 1000, a->lat, a->lon, ac_alt_key(a));
            }
            alerts_update(now_ms);
            stats_update(now_ms);
            if (follow_addr) { ac_t *a = ac_find(follow_addr); if (a && a->has_pos) { selected_addr = follow_addr; if (!start_view) center_on(a); follow_addr = 0; } }
        }
        else fetch_errors++;
        xfree(buf);
        break;
    case F_RECEIVER:
        if (ok) {
            js_t j; char key[16]; int first = 1;
            js_init(&j, buf, len);
            if (js_eat(&j, '{')) {
                double lat = 0, lon = 0; int hl = 0, hn = 0;
                while (js_member(&j, &first, key, sizeof(key))) {
                    int c = js_peek(&j);
                    if (seq(key, "lat") && c != 'n') { lat = js_num(&j); hl = 1; }
                    else if (seq(key, "lon") && c != 'n') { lon = js_num(&j); hn = 1; }
                    else if (seq(key, "refresh") && c != 'n') { double r = js_num(&j); refresh_ms = CLAMP(r, 500, 10000); }
                    else js_skip(&j);
                }
                if (hl && hn) { rx_lat = lat; rx_lon = lon; have_rx = 1; rings_build(); }
                no_rx = !have_rx;
            }
            {
                char m[96]; sb_t b; sb_init(&b, m, sizeof(m));
                sb_s(&b, "plotter: receiver ");
                if (have_rx) { sb_f(&b, rx_lat, 4); sb_s(&b, ", "); sb_f(&b, rx_lon, 4); }
                else sb_s(&b, "position not set");
                logs(m);
            }
            if (!start_view) go_home();
        } else {
            rx_requested = 0;   /* retry later */
            if (!have_rx && V.z == 3) go_home();
        }
        xfree(buf);
        break;
    case F_BASEMAP:
        if (ok) { if (!map_load((const u8 *)buf, len)) logs("plotter: basemap.bin is invalid"); }
        else logs("plotter: basemap.bin did not load");
        xfree(buf);   /* decoded into its own arrays */
        base_dirty = 1;
        break;
    case F_OSM:
        osm_loaded(idx, buf, len, status);
        break;
    case F_HIST: case F_HIST_LIST:
        hist_fetched(kind, idx, buf, len, ok);
        overlay_dirty = 1;
        break;
    case F_OUTLINE:
        if (ok) { outline_loaded(buf, len); base_dirty = 1; }
        else if (ol_state == 1) ol_state = 3;
        xfree(buf);
        break;
    case F_AERO:
        aero_state = ok && aero_load((const u8 *)buf, len) ? 2 : 3;
        if (aero_state == 3) logs("plotter: aero.bin did not load");
        xfree(buf);
        base_dirty = 1;
        break;
    case F_OBST:
        obst_state = ok && obst_load((const u8 *)buf, len) ? 2 : 3;
        if (obst_state == 3) logs("plotter: obstacles.bin did not load");
        xfree(buf);
        base_dirty = 1;
        break;
    case F_RANGE:
        if (ok) { bands_loaded(buf, len); band_state = 2; base_dirty = 1; } else band_state = 3;
        xfree(buf);
        break;
    case F_SEEN:
        if (ok) seen_loaded(buf, len); else seen_state = 3;
        xfree(buf);
        overlay_dirty = 1;
        break;
    case F_FLIGHTS:
        if (ok) swim_loaded(buf, len); else swim_state = 3;
        xfree(buf);
        overlay_dirty = 1;
        break;
    case F_FAA:
        if (ok) faa_loaded(buf, len); else faa_state = 3;
        xfree(buf);
        overlay_dirty = 1;
        break;
    case F_FILED:
        filed_loaded(idx, buf, len, ok);
        xfree(buf);
        overlay_dirty = 1;
        break;
    case F_LOGBOOK:
        logbook_loaded(idx, buf, len, ok);
        xfree(buf);
        overlay_dirty = 1;
        break;
    case F_COMPARE:
        if (ok) compare_loaded(buf, len); else agg_state = 3;
        xfree(buf);
        overlay_dirty = 1;
        break;
    case F_SURFACE:
        if (ok) surface_loaded(buf, len); else srf_state = status == 404 ? 3 : 4;
        xfree(buf);
        overlay_dirty = 1;
        break;
    case F_TRACKS:
        if (ok) tracks_loaded(buf, len); else trk_state = status == 404 ? 3 : 4;
        xfree(buf);
        overlay_dirty = 1;
        break;
    case F_RELIEF:
        relief_loaded(idx, buf, len, status);
        break;
    case F_STATS:
        if (ok) { stats_loaded(buf, len); stats_state = 2; } else stats_state = 3;
        xfree(buf);
        overlay_dirty = 1;
        break;
    case F_FSTATIONS:
        if (ok) stations_loaded(buf, len); else stations_state = 0;
        xfree(buf);
        break;
    case F_ROUTES:
        routes_fetched(buf, len, ok, now_ms);
        overlay_dirty = 1;
        break;
    case F_DB: case F_TYPES:
        db_loaded(idx, buf, len, ok);
        overlay_dirty = 1;
        break;
    default:
        xfree(buf);
    }
}

#include "boardpage.h"

/* ---- lifecycle ----------------------------------------------------------- */
EXPORT(config_buf)
char *config_buf(void) { return cfg; }

/* config text: key=value lines (basemap, db, classic) */
EXPORT(init)
void init(u32 len) {
    if (len >= sizeof(cfg)) len = sizeof(cfg) - 1;
    cfg[len] = 0;
    char *p = cfg;
    while (*p) {
        char *k = p, *v = 0;
        while (*p && *p != '\n') { if (*p == '=' && !v) { *p = 0; v = p + 1; } p++; }
        if (*p) *p++ = 0;
        if (!v) continue;
        if (seq(k, "basemap")) scpy(basemap_url, v, sizeof(basemap_url));
        else if (seq(k, "db")) scpy(db_folder, v, sizeof(db_folder));
        else if (seq(k, "classic")) scpy(classic_url, v, sizeof(classic_url));
        else if (seq(k, "osm")) scpy(osm_url, v, sizeof(osm_url));
        else if (seq(k, "chunks")) scpy(chunks_url, v, sizeof(chunks_url));
        else if (seq(k, "routes")) scpy(routes_url, v, sizeof(routes_url));
        else if (seq(k, "routes_on")) routes_on = v[0] == '1';
        else if (seq(k, "settings")) settings_load(v);
        else if (seq(k, "fisb")) fisb_on = v[0] == '1';
        else if (seq(k, "fisb_stations")) scpy(fisb_stations_url, v, sizeof(fisb_stations_url));
        else if (seq(k, "aero")) scpy(aero_url, v, sizeof(aero_url));
        else if (seq(k, "obstacles")) scpy(obst_url, v, sizeof(obst_url));
        else if (seq(k, "airport")) { scpy(bd_pin_id, v, sizeof(bd_pin_id)); for (char *c = bd_pin_id; *c; c++) *c = up_c(*c); bd_pin = -1; if (bd_pin_id[0]) show_board = 1; }
        else if (seq(k, "embed")) embed = v[0] == '1';
        else if (seq(k, "select")) { int non; follow_addr = parse_hex(v, &non) | (non ? NONICAO : 0); }
        else if (seq(k, "epoch")) { js_t j; js_init(&j, v, slen(v)); wall_epoch = js_num(&j); }
        else if (seq(k, "lat") || seq(k, "lon") || seq(k, "zoom")) {
            js_t j; js_init(&j, v, slen(v));
            double d = js_num(&j);
            if (seq(k, "lat")) start_lat = d; else if (seq(k, "lon")) start_lon = d; else start_zoom = d;
        }
    }
    if (embed) { show_list = 0; show_board = 0; show_stats = 0; }
    if (start_lat >= -85 && start_lat <= 85 && start_lon >= -180 && start_lon <= 180) start_view = 1;
    acs = xcalloc(MAX_AC * sizeof(ac_t));
    go_home();
    if (start_view) {
        V.cx = merc_x(start_lon); V.cy = merc_y(start_lat);
        if (start_zoom > 0) V.z = start_zoom;
        view_update();
    }
}

EXPORT(resize)
void resize(int w, int h, double dpr) {
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    if (w == V.W && h == V.H && (float)dpr == V.dpr && FB) return;
    xfree(FB); xfree(BASE); xfree(MAPBUF); xfree(ACC.a); xfree(ACC.bits);
    V.W = w; V.H = h; V.dpr = (float)CLAMP(dpr, 0.5, 4);
    compact = V.W < 700 * V.dpr;
    FB = xmalloc((u32)w * (u32)h * 4);
    BASE = xmalloc((u32)w * (u32)h * 4);
    MAPBUF = fisb_on ? xmalloc((u32)w * (u32)h * 4) : 0;
    ACC.a = xcalloc((u32)(w + 2) * (u32)h * sizeof(float));
    ACC.w = w; ACC.h = h; ACC.bw = (w + 2 + 31) >> 5;
    ACC.bits = xcalloc((u32)ACC.bw * (u32)h * 4);
    acc_reset(&ACC);
    acc_noclip(&ACC);
    view_update();
    layout_buttons();
    if (show_list < 0) show_list = V.W >= 900 * V.dpr;
    base_dirty = 1;
}

/* FIS-B: the loader writes an event's hex into fisb_buf and calls fisb */
EXPORT(fisb_buf)
char *fisb_buf(void) { return fisb_hex; }
EXPORT(fisb)
void fisb(u32 len, double received_ms) { fisb_uplink(len, received_ms); }
EXPORT(fisb_debug)
const char *fisb_debug(void) { return fisb_dump(); }

EXPORT(fb)
u32 *fb(void) { return FB; }

/* called every animation frame; returns 1 when the framebuffer changed */
EXPORT(frame)
int frame(double t) {
    now_ms = t;
    if (!FB) return 0;
    if (!basemap_requested) { basemap_requested = 1; request(F_BASEMAP, 0, basemap_url, 0); }
    if (!rx_requested && (!last_rx_request || t - last_rx_request > 5000)) {
        rx_requested = 1; last_rx_request = t;
        request(F_RECEIVER, 0, "data/receiver.json", 1);
    }
    if (!ac_inflight && t - last_ac_request >= refresh_ms) {
        ac_inflight = 1; last_ac_request = t;
        request(F_AIRCRAFT, 0, "data/aircraft.json", 1);
    }
    if (ac_inflight && t - last_ac_request > 15000) ac_inflight = 0;   /* lost request */
    db_pump();
    osm_pump();
    hist_pump();
    routes_pump(t);
    if (have_rx && (map_layers & ML_OUTLINE) && (ol_state == 0 || (ol_state != 1 && t - ol_ms > 600000))) {
        ol_state = 1; ol_ms = t; request(F_OUTLINE, 0, "data/outline.json", 1);
    }
    relief_pump();
    if ((have_rx || no_rx) && aero_state == 0) { aero_state = 1; request(F_AERO, 0, aero_url, 0); }   /* airports for the board */
    {   /* arrivals and departures; range by altitude band; the extras service's files */
        static double ap_ms, band_local_ms, seen_bg_ms;
        if (t - ap_ms > 1000) { ap_ms = t; airports_update(); }
        /* the FAA's flight plans and reported movements: every 30 s, every 10 min if the server has none */
        if (swim_early && ap_ready && swim_state == 2) { swim_early = 0; swim_state = 0; }
        if ((have_rx || no_rx) && swim_state != 1 && (swim_state == 0 || t - swim_ms > (swim_state == 3 ? 600000 : 30000))) {
            swim_state = 1; swim_ms = t; request(F_FLIGHTS, 0, "extras/flights.json", 1);
        }
        /* FAA delays and TFRs: every 5 minutes, every 30 if the server has none */
        if ((map_layers & ML_TFR || show_board) && faa_state != 1 && (faa_state == 0 || t - faa_ms > (faa_state == 3 ? 1800000 : 300000))) {
            faa_state = 1; faa_ms = t; request(F_FAA, 0, "extras/faa.json", 1);
        }
        logbook_pump();
        filed_pump();
        surface_pump(t);   /* the FAA's surface radar, zoomed in at a big airport */
        tracks_pump(t);    /* FAA approach radar and TFMS tracks of aircraft not heard here */
        if (have_rx && (map_layers & ML_BANDS)) {
            if (band_state == 0 || (band_state != 1 && t - band_ms > 600000)) { band_state = 1; band_ms = t; request(F_RANGE, 0, "extras/range.json", 1); }
            if (!band_server && band_state == 3 && t - band_local_ms > 60000) { band_local_ms = t; bands_local(); base_dirty = 1; }
        }
        if (((map_layers & ML_AGG) || show_stats) && agg_state != 1 && (agg_state == 0 || t - agg_ms > (agg_state == 3 ? 300000 : 15000))) {
            agg_state = 1; agg_ms = t; request(F_COMPARE, 0, "extras/compare.json", 1);
        }
        if (interest_on && seen_state != 1 && !(show_stats && stats_tab == 1) && (seen_state == 0 || t - seen_bg_ms > (seen_state == 3 ? 600000 : 120000))) {
            seen_bg_ms = t; seen_state = 1; seen_ms = t; request(F_SEEN, 0, "extras/seen.json", 1);
        }
    }
    {   /* replay: keep about as much as the trail history setting reaches back */
        static double prune_ms;
        if (t - prune_ms > 60000 && json_now > 0) { prune_ms = t; double cut = json_now - (MAX(hist_minutes, 60) + 10) * 60.0; rp_prune(rp_page ? MIN(cut, rp_t - 2 * 3600) : cut); }
    }
    if (rp_on) {
        rp_tick(t);
        rp_build(t);
        overlay_dirty = 1;
        if (fisb_on && ftimes_n >= 2) {   /* the weather follows the replay clock */
            int k = 0;
            for (int i = 0; i < ftimes_n; i++) if (ftimes[i] <= rp_t * 1000) k = i;
            fplaying = 0;
            frame_select(k);
        }
    }
    if (embed) embed_report(); else url_update(t);
    if (fisb_on) {
        if (!stations_state && fisb_stations_url[0] && fisb_uplinks) { stations_state = 1; request(F_FSTATIONS, 0, fisb_stations_url, 0); }
        if (pireps_stale) { pireps_stale = 0; for (u32 i = 0; i < ftext_n; i++) if (ftexts[i].kind == TK_PIREP) pirep_locate(&ftexts[i]); }
        if (t - fisb_last_expire_frame > 10000) { fisb_last_expire_frame = t; fisb_expire(fb_wall()); }
        /* new products and advisories starting or ending redraw the map at most every 2 s */
        if ((fisb_dirty || t - fisb_redraw_ms > 60000) && !dragging && t - fisb_redraw_ms > 2000) {
            fisb_dirty = 0; fisb_redraw_ms = t; fisb_redraw = 1; overlay_dirty = 1;
            frames_update();
        }
        frames_tick(t);
    }
    /* new tiles redraw the base at most ~7 times a second */
    if (osm_dirty && !dragging && t - osm_dirty_ms > 150) { osm_dirty = 0; osm_dirty_ms = t; base_dirty = 1; }
    if (base_partial && !dragging) base_dirty = 1;   /* drag over: full redraw with labels */
    if (fisb_redraw && !base_dirty && !dragging) { fisb_redraw = 0; render_weather(); overlay_dirty = 1; }
    if (base_dirty) {
        if (!(dragging && moved && !pinching && shift_base())) render_base();
        base_dirty = 0; overlay_dirty = 1; fisb_redraw = 0;
    }
    /* aircraft move by dead reckoning, so redraw at ~20 fps when idle */
    if (overlay_dirty || t - last_overlay_ms > 50) {
        render_overlay();
        overlay_dirty = 0;
        return 1;
    }
    return 0;
}

/* for the tests: where the panels are (Options origin, column width, row height, columns; toolbar bottom; list origin) */
EXPORT(layout_debug)
float *layout_debug(void) {
    static float g[8];
    g[0] = op_x0; g[1] = op_y0 - op_scroll; g[2] = op_col_w; g[3] = op_row_h; g[4] = (float)op_cols(); g[5] = toolbar_y1; g[6] = sb_x0; g[7] = sb_y0;
    return g;
}

/* for the tests: where a position is on the screen */
EXPORT(screen_xy)
float *screen_xy(double lat, double lon) {
    static float g[2];
    g[0] = (float)((merc_x(lon) - V.vx0) * V.scale); g[1] = (float)((merc_y(lat) - V.vy0) * V.scale);
    return g;
}

/* for the tests: a line of state, and the info panel's text as last drawn */
EXPORT(state_debug)
const char *state_debug(void) {
    static char t[1600];
    sb_t b; sb_init(&b, t, sizeof(t));
    view_begin();
    int drawn = 0, first = -1;
    for (int i = 0; i < nac; i++) if (acs[i].drawn) { drawn++; if (first < 0 || acs[i].addr < acs[first].addr) first = i; }
    sb_s(&b, "drawn="); sb_i(&b, drawn);
    sb_s(&b, " listed="); sb_i(&b, list_n);
    sb_s(&b, " laf="); sb_i(&b, list_ap_dir); sb_c(&b, ':'); sb_s(&b, list_ap_id[0] ? list_ap_id : "-"); sb_c(&b, ':');
    { int nl = 0; if (list_ap_dir) for (int i = 0; i < nac && nl < 12; i++) if (ac_shown(&acs[i]) && acs[i].flight[0]) { if (nl++) sb_c(&b, ','); sb_s(&b, acs[i].flight); } }
    sb_s(&b, " lab=");
    for (int i = 0; i < la_nbtn; i++) { if (i) sb_c(&b, ','); sb_i(&b, (s64)((la_btn[i][0] + la_btn[i][2]) / 2)); sb_c(&b, '@'); sb_i(&b, (s64)((la_btn[i][1] + la_btn[i][3]) / 2)); }
    sb_s(&b, " alerts="); sb_i(&b, al_n);
    sb_s(&b, " sel="); { const ac_t *a = selected_addr ? ac_find(selected_addr) : 0; sb_s(&b, a ? a->hex : "-"); }
    if (info_log_y1 > 0) { sb_s(&b, " logy="); sb_i(&b, (s64)info_log_y0); }
    sb_s(&b, " tip="); { const ac_t *a = tip_addr ? ac_find(tip_addr) : 0; sb_s(&b, a && tip_on ? a->hex : "-"); }
    if (first >= 0) { sb_s(&b, " first="); sb_s(&b, acs[first].hex); sb_c(&b, ','); sb_i(&b, (s64)acs[first].sx); sb_c(&b, ','); sb_i(&b, (s64)acs[first].sy); }
    view_end();
    double t0, t1; rp_range(&t0, &t1);
    sb_s(&b, " rp="); sb_i(&b, rp_on); sb_s(&b, " rp_n="); sb_i(&b, rp_n); sb_s(&b, " rp_total="); sb_i(&b, rp_total);
    sb_s(&b, " rp_span="); sb_i(&b, (s64)(t1 - t0)); sb_s(&b, " rp_t="); sb_i(&b, (s64)(rp_t ? t1 - rp_t : -1)); sb_s(&b, " playing="); sb_i(&b, rp_playing);
    sb_s(&b, " watch="); sb_i(&b, nwatch); sb_s(&b, " search="); sb_i(&b, search_open); sb_c(&b, ':'); sb_s(&b, search_q);
    sb_s(&b, " st_n="); sb_i(&b, st_n); sb_s(&b, " stats="); sb_i(&b, stats_state); sb_s(&b, " range="); sb_i(&b, (s64)sv_range[2]);
    sb_s(&b, " outline="); sb_i(&b, ol_n); sb_s(&b, " aero="); sb_i(&b, aero_state); sb_c(&b, '/'); sb_i(&b, naspace); sb_c(&b, '/'); sb_i(&b, nrwy);
    sb_s(&b, " compact="); sb_i(&b, compact); sb_s(&b, " sheet="); sb_i(&b, (s64)sheet_y0); sb_s(&b, " zoombtn="); { int z = 0; for (int i = 0; i < nbuttons; i++) if (buttons[i].id == B_ZOOM_IN) z = 1; sb_i(&b, z); } sb_s(&b, " cols="); sb_i(&b, op_cols());
    sb_s(&b, " ap="); sb_i(&b, nairport); sb_c(&b, '/'); sb_i(&b, (s64)nap_near); sb_s(&b, " ev="); sb_i(&b, apev_n);
    sb_s(&b, " obst="); sb_i(&b, (s64)nobst); sb_s(&b, " relief="); sb_i(&b, relief_used); sb_s(&b, " agg="); sb_i(&b, agg_n);
    sb_s(&b, " seen="); sb_i(&b, seen_total); sb_s(&b, " clusters="); sb_i(&b, n_clusters);
    { int bins = 0; for (int k = 0; k < 3; k++) for (int m = 0; m < BAND_BINS; m++) bins += band_nm[k][m] > 0; sb_s(&b, " bands="); sb_i(&b, band_server); sb_c(&b, '/'); sb_i(&b, bins); }
    sb_s(&b, " stab="); sb_i(&b, stats_tab); sb_s(&b, " tab="); sb_i(&b, (s64)st_tab_x0); sb_c(&b, ','); sb_i(&b, (s64)st_tab_x1); sb_c(&b, ','); sb_i(&b, (s64)st_tab_y1);
    sb_s(&b, " pf="); sb_i(&b, (s64)pf_cx0); sb_c(&b, ','); sb_i(&b, (s64)pf_y0); sb_c(&b, ','); sb_i(&b, (s64)pf_cx1); sb_c(&b, ','); sb_i(&b, (s64)pf_y1);
    sb_s(&b, " swim="); sb_i(&b, swim_state); sb_c(&b, '/'); sb_i(&b, swf_count);
    sb_s(&b, " div=");
    { int nd = 0; for (int i = 0; i < nac; i++) if (swim_diverted(&acs[i])) { if (nd++) sb_c(&b, ','); sb_s(&b, acs[i].flight); } }
    sb_s(&b, " evs=");
    for (int i = 0, nl = 0; i < apev_n && nl < 24; i++) { const apev_t *e = &apevs[i]; if (e->t < 0) continue; if (nl++) sb_c(&b, ','); sb_s(&b, e->flight); sb_c(&b, ':'); sb_c(&b, e->kind == 1 ? 'A' : e->kind == 2 ? 'D' : 'G'); sb_s(&b, ev_runway(e)); sb_c(&b, '@'); sb_s(&b, e->ap < nairport ? airports[e->ap].id : "?"); if (e->src) sb_c(&b, '*'); }
    sb_s(&b, " z="); sb_f(&b, V.z, 2); sb_s(&b, " board="); sb_i(&b, show_board); sb_c(&b, '/'); sb_i(&b, bd_nrows);
    sb_s(&b, " bq="); sb_s(&b, bd_q); sb_s(&b, " pin="); sb_s(&b, bd_pin_id);
    { u16 tmp[16]; sb_s(&b, " due="); sb_i(&b, bd_pin >= 0 ? swim_expected((u32)bd_pin, json_now, tmp, 16) : 0); }
    sb_s(&b, " atis="); sb_i(&b, swa_n); if (swa_n) { sb_c(&b, ':'); sb_s(&b, airports[swa[0].ap].id); sb_c(&b, '/'); sb_s(&b, swa[0].code); sb_c(&b, '/'); sb_s(&b, swa[0].rvr[0] ? "rvr" : "-"); if (swa[0].cfg[0]) sb_s(&b, "/cfg"); }
    sb_s(&b, " edct=");
    { int ne = 0; for (int i = 0; i < SWF_N; i++) if (swf[i].used && swf[i].edct > 0 && !swf[i].dep_act) { if (ne++) sb_c(&b, ','); sb_s(&b, swf[i].cs); } }
    sb_s(&b, " hold=");
    { int nh = 0; for (int i = 0; i < nac; i++) if (acs[i].holding) { if (nh++) sb_c(&b, ','); sb_s(&b, acs[i].flight); } }
    sb_s(&b, " faa="); sb_i(&b, faa_state); sb_c(&b, '/'); sb_i(&b, fdl_n); sb_c(&b, '/'); sb_i(&b, tfr_n);
    sb_s(&b, " tfr=");
    { int nt = 0; for (int i = 0; i < nac; i++) { int st = faa_tfr_state(&acs[i]); if (st) { if (nt++) sb_c(&b, ','); sb_s(&b, acs[i].flight); sb_c(&b, ':'); sb_i(&b, st); } } }
    sb_s(&b, " fp="); sb_i(&b, faa_sel); sb_c(&b, ':'); sb_s(&b, faa_sel == 2 ? tfrs[faa_sel_idx].id : faa_sel == 1 ? airports[faa_sel_idx].id : "-");
    sb_s(&b, " odd=");
    { int no = 0; for (int i = 0; i < nac; i++) { int o = off_route_nm(&acs[i]) > 0, l = low_far(&acs[i]); if (o || l) { if (no++) sb_c(&b, ','); sb_s(&b, acs[i].flight); sb_c(&b, ':'); if (o) sb_c(&b, 'o'); if (l) sb_c(&b, 'l'); } } }
    sb_s(&b, " loit=");
    { int nl = 0; for (int i = 0; i < nac; i++) if (acs[i].loiter_min) { if (nl++) sb_c(&b, ','); sb_s(&b, acs[i].flight); sb_c(&b, ':'); sb_i(&b, acs[i].loiter_min); } }
    sb_s(&b, " frp=");
    { const ac_t *fa = selected_addr ? ac_find(selected_addr) : 0; int sg = fa ? filed_on_segment(fa) : -1;
      if (sg >= 0) { sb_i(&b, fr_npt); sb_c(&b, '@'); sb_i(&b, sg); } else sb_c(&b, '-'); }
    sb_s(&b, " em=");
    { int ne = 0; for (int i = 0; i < nac; i++) if (ac_emergency(&acs[i]) && emerg_nearest(&acs[i])) { if (ne++) sb_c(&b, ','); sb_s(&b, acs[i].flight); sb_c(&b, '>'); sb_s(&b, airports[em_ai[0]].id); } }
    sb_s(&b, " ga=");
    { int ng = 0; for (int i = 0; i < nac; i++) if (ga_recent(acs[i].addr)) { if (ng++) sb_c(&b, ','); sb_s(&b, acs[i].flight); } }
    if (bd_pin >= 0 && ap_ready) {
        u16 tmp[16];
        sb_s(&b, " clr="); sb_i(&b, swim_cleared((u32)bd_pin, json_now, tmp, 16));
        sb_s(&b, " dl="); sb_i(&b, faa_delays_at((u32)bd_pin));
        approach_scan((u32)bd_pin);
        sb_s(&b, " fin=");
        for (int k = 0; k < fin_ne; k++) {
            if (k) sb_c(&b, ';');
            sb_s(&b, rwy_end_name(fin_e[k].rwy, fin_e[k].end)); sb_c(&b, ':');
            for (int i = 0; i < fin_e[k].n; i++) { const ac_t *c = ac_find(fin_e[k].ac[i].addr); if (i) sb_c(&b, ','); sb_s(&b, c ? c->flight : "?"); }
        }
    }
    sb_s(&b, " bh=");
    for (int i = 0; i < bd_nhdr && i < 4; i++) { if (i) sb_c(&b, ','); sb_s(&b, airports[bd_hdr[i].ap].id); sb_c(&b, '@'); sb_i(&b, (s64)((bd_hdr[i].y0 + bd_hdr[i].y1) / 2)); }
    return t;
}
EXPORT(info_text)
const char *info_text(void) {
    static char t[MAXL * 74];
    sb_t b; sb_init(&b, t, sizeof(t));
    for (int i = 0; i < nlines; i++) { if (line_font[i] == (u8)-1) continue; sb_s(&b, lines[i]); sb_c(&b, '\n'); }
    return t;
}
