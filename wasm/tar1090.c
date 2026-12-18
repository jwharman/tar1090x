/*
 * tar1090 WebAssembly core.
 *
 * Freestanding C (no libc, no Emscripten runtime) compiled with
 *   clang --target=wasm32 -O3 -nostdlib
 * see build.sh.  The JS glue lives in html/wasm.js and every routine here has a
 * JavaScript fallback, so the page keeps working where WebAssembly is missing.
 *
 * Exports
 *   scratch(size)              -> pointer to a reusable buffer of at least size bytes
 *   bincraft_decode(p, n, out) -> aircraft count; fills out[] with BC_FIELDS doubles each
 *   geoid_alloc()              -> pointer to the 721x1440 EGM96 grid (allocated once;
 *                                 invalidates earlier scratch pointers)
 *   geoid_decode(p, n)         -> 1 on success; unpacks egm96.bin into the grid
 *   geoid_height(lat, lon)     -> EGM96 geoid height (m) above the WGS84 ellipsoid
 *   fisb_deinterleave(src,dst) -> 552 interleaved bytes -> 432 payload bytes
 *   fisb_hex_deinterleave(s,d) -> 1104 ASCII hex chars -> 432 payload bytes (0 on bad hex)
 *   fisb_grid_rle(id,d,n,bins) -> run-length decode of a global block product into 128 bins
 */

typedef unsigned char u8;
typedef signed char s8;
typedef unsigned short u16;
typedef short s16;
typedef unsigned int u32;
typedef int s32;
typedef unsigned long size_t;

#define EXPORT(name) __attribute__((export_name(#name)))
#define NaN __builtin_nan("")
#define PAGE 65536u

extern unsigned char __heap_base;

/* ---------------------------------------------------------------- memory */

static u32 perm_top;      /* end of permanent allocations (the geoid grid) */
static u32 scratch_size;  /* bytes reserved above perm_top for scratch */

static int ensure(u32 end) {
    u32 have = __builtin_wasm_memory_size(0) * PAGE;
    if (end <= have) return 1;
    u32 pages = (end - have + PAGE - 1) / PAGE;
    return __builtin_wasm_memory_grow(0, pages) != (size_t)-1;
}

static void init_heap(void) {
    if (!perm_top) perm_top = ((u32)(size_t)&__heap_base + 15) & ~15u;
}

EXPORT(scratch)
u32 scratch(u32 size) {
    init_heap();
    if (size > scratch_size) {
        if (!ensure(perm_top + size)) return 0;
        scratch_size = size;
    }
    return perm_top;
}

/* ------------------------------------------------------------ binCraft */

/*
 * Output layout per aircraft (doubles, NaN = field absent / invalid).
 * Keep in sync with BC in html/wasm.js.
 */
enum {
    F_HEX, F_TILDE, F_SEEN, F_SEEN_POS, F_LON, F_LAT, F_BARO_RATE, F_GEOM_RATE,
    F_ALT_BARO, F_ALT_GEOM, F_MCP, F_FMS, F_QNH, F_NAV_HEADING, F_SQUAWK, F_GS,
    F_MACH, F_ROLL, F_TRACK, F_TRACK_RATE, F_MAG_HEADING, F_TRUE_HEADING, F_WD, F_WS,
    F_OAT, F_TAT, F_TAS, F_IAS, F_RC, F_MESSAGES, F_CATEGORY, F_NIC,
    F_NAV_MODES, F_EMERGENCY, F_TYPE, F_AIRGROUND, F_NAV_ALT_SRC, F_SIL_TYPE, F_ADSB_V, F_ADSR_V,
    F_TISB_V, F_NAC_P, F_NAC_V, F_SIL, F_GVA, F_SDA, F_NIC_A, F_NIC_C,
    F_NIC_BARO, F_ALERT1, F_SPI, F_FLIGHT_VALID, F_DBFLAGS, F_RECEIVERS, F_RSSI_RAW, F_EXTRA_FLAGS,
    F_CALC_TRACK, F_RID,
    BC_FIELDS
};

EXPORT(bincraft_fields)
u32 bincraft_fields(void) { return BC_FIELDS; }

static inline u16 rd_u16(const u8 *p, u32 i) { return (u16)(p[2 * i] | (p[2 * i + 1] << 8)); }
static inline s16 rd_s16(const u8 *p, u32 i) { return (s16)rd_u16(p, i); }
static inline u32 rd_u32(const u8 *p, u32 i) {
    p += 4 * i;
    return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}
static inline s32 rd_s32(const u8 *p, u32 i) { return (s32)rd_u32(p, i); }

#define V(bit_byte, mask, val) (((a[bit_byte]) & (mask)) ? (double)(val) : NaN)

/*
 * buf/len: the whole binCraft message.  nogps_only mirrors the JS global.
 * Returns the aircraft count, or -1 on a malformed header.
 */
EXPORT(bincraft_decode)
s32 bincraft_decode(u8 *buf, u32 len, double *out, s32 nogps_only) {
    if (len < 52) return -1;
    const u32 stride = rd_u32(buf, 2);
    if (stride < 108 || (stride & 3) || stride > len) return -1;
    const u32 version = rd_u32(buf, 10);
    const int new_seen = version >= 20240218;
    if (new_seen && stride < 112) return -1;
    const u32 rid_word = new_seen ? 28 : 27;
    const u32 rid_stride = new_seen ? 116 : 112;
    const int use_rate = rd_u32(buf, 12) & 1;

    s32 count = 0;
    for (u32 off = stride; off + stride <= len; off += stride, count++) {
        u8 *a = buf + off;
        double *o = out + (size_t)count * BC_FIELDS;
        const s32 w0 = rd_s32(a, 0);

        o[F_HEX] = (double)(w0 & ((1 << 24) - 1));
        o[F_TILDE] = (w0 & (1 << 24)) ? 1 : 0;

        double seen, seen_pos;
        if (new_seen) { seen = rd_s32(a, 1) / 10.0; seen_pos = rd_s32(a, 27) / 10.0; }
        else { seen_pos = rd_u16(a, 2) / 10.0; seen = rd_u16(a, 3) / 10.0; }

        const s32 lat_raw = rd_s32(a, 3);
        const u8 extra = a[106];
        if ((extra & 1) && nogps_only && lat_raw != 2147483647) a[73] |= 64 | 16;

        o[F_SEEN] = seen;
        o[F_SEEN_POS] = V(73, 64, seen_pos);
        o[F_LON] = V(73, 64, rd_s32(a, 2) / 1e6);
        o[F_LAT] = V(73, 64, lat_raw / 1e6);
        o[F_BARO_RATE] = V(75, 1, rd_s16(a, 8) * 8);
        o[F_GEOM_RATE] = V(75, 2, rd_s16(a, 9) * 8);
        o[F_ALT_BARO] = V(73, 16, rd_s16(a, 10) * 25);
        o[F_ALT_GEOM] = V(73, 32, rd_s16(a, 11) * 25);
        o[F_MCP] = V(76, 64, rd_u16(a, 12) * 4);
        o[F_FMS] = V(76, 128, rd_u16(a, 13) * 4);
        o[F_QNH] = V(76, 32, rd_s16(a, 14) / 10.0);
        o[F_NAV_HEADING] = V(77, 2, rd_s16(a, 15) / 90.0);
        o[F_SQUAWK] = V(76, 4, rd_u16(a, 16));
        o[F_GS] = V(73, 128, rd_s16(a, 17) / 10.0);
        o[F_MACH] = V(74, 4, rd_s16(a, 18) / 1000.0);
        o[F_ROLL] = V(74, 32, rd_s16(a, 19) / 100.0);
        const double track = rd_s16(a, 20) / 90.0;
        o[F_TRACK] = V(74, 8, track);
        /* The JS decoder clears track before deriving calc_track from it, so
         * calc_track is always undefined; keep that behaviour. */
        o[F_CALC_TRACK] = NaN;
        o[F_TRACK_RATE] = V(74, 16, rd_s16(a, 21) / 100.0);
        o[F_MAG_HEADING] = V(74, 64, rd_s16(a, 22) / 90.0);
        o[F_TRUE_HEADING] = V(74, 128, rd_s16(a, 23) / 90.0);
        o[F_WD] = V(77, 16, rd_s16(a, 24));
        o[F_WS] = V(77, 16, rd_s16(a, 25));
        o[F_OAT] = V(77, 32, rd_s16(a, 26));
        o[F_TAT] = V(77, 32, rd_s16(a, 27));
        o[F_TAS] = V(74, 2, rd_u16(a, 28));
        o[F_IAS] = V(74, 1, rd_u16(a, 29));
        o[F_RC] = rd_u16(a, 30);
        o[F_MESSAGES] = use_rate ? rd_u16(a, 31) / 10.0 : (double)rd_u16(a, 31);
        o[F_CATEGORY] = a[64];
        o[F_NIC] = a[65];
        o[F_NAV_MODES] = V(77, 4, a[66]);
        o[F_EMERGENCY] = V(76, 8, a[67] & 15);
        o[F_TYPE] = (a[67] & 240) >> 4;
        o[F_AIRGROUND] = a[68] & 15;
        o[F_NAV_ALT_SRC] = V(77, 1, (a[68] & 240) >> 4);
        o[F_SIL_TYPE] = a[69] & 15;
        o[F_ADSB_V] = (a[69] & 240) >> 4;
        o[F_ADSR_V] = a[70] & 15;
        o[F_TISB_V] = (a[70] & 240) >> 4;
        o[F_NAC_P] = V(75, 32, a[71] & 15);
        o[F_NAC_V] = V(75, 64, (a[71] & 240) >> 4);
        o[F_SIL] = V(75, 128, a[72] & 3);
        o[F_GVA] = V(76, 1, (a[72] & 12) >> 2);
        o[F_SDA] = V(76, 2, (a[72] & 48) >> 4);
        o[F_NIC_A] = V(75, 4, (a[72] & 64) >> 6);
        o[F_NIC_C] = V(75, 8, (a[72] & 128) >> 7);
        o[F_NIC_BARO] = V(75, 16, a[73] & 1);
        o[F_ALERT1] = V(77, 8, (a[73] & 2) >> 1);
        o[F_SPI] = V(76, 16, (a[73] & 4) >> 2);
        o[F_FLIGHT_VALID] = (a[73] & 8) ? 1 : 0;
        o[F_DBFLAGS] = rd_u16(a, 43);
        o[F_RECEIVERS] = a[104];
        o[F_RSSI_RAW] = a[105];
        o[F_EXTRA_FLAGS] = extra;
        o[F_RID] = stride == rid_stride ? (double)rd_u32(a, rid_word) : NaN;
    }
    return count;
}

/* ---------------------------------------------------------------- EGM96 */

#define GEOID_ROWS 721
#define GEOID_COLS 1440
static s16 *geoid;
static int geoid_ready;

EXPORT(geoid_alloc)
u32 geoid_alloc(void) {
    init_heap();
    if (geoid) return (u32)(size_t)geoid;
    /* The grid takes the scratch area's place; scratch only lives for one call,
     * so it simply moves above the grid on its next use. */
    const u32 bytes = GEOID_ROWS * GEOID_COLS * 2;
    if (!ensure(perm_top + bytes)) return 0;
    geoid = (s16 *)(size_t)perm_top;
    perm_top += (bytes + 15) & ~15u;
    scratch_size = 0;
    return (u32)(size_t)geoid;
}

/* egm96.bin: second-order deltas of the centimetre grid, zigzag + LEB128. */
EXPORT(geoid_decode)
s32 geoid_decode(const u8 *p, u32 n) {
    if (!geoid) return 0;
    s32 v = 0, d = 0;
    u32 i = 0;
    for (u32 k = 0; k < GEOID_ROWS * GEOID_COLS; k++) {
        u32 z = 0, shift = 0;
        for (;;) {
            if (i >= n || shift > 28) return 0;
            u8 b = p[i++];
            z |= (u32)(b & 0x7f) << shift;
            if (!(b & 0x80)) break;
            shift += 7;
        }
        d += (s32)(z >> 1) ^ -(s32)(z & 1);
        v += d;
        geoid[k] = (s16)v;
    }
    geoid_ready = i == n;
    return geoid_ready;
}

static const double PI = 3.141592653589793;
static const double STEP = 0.25 * (3.141592653589793 / 180);

static inline double floor_(double x) { return __builtin_floor(x); }
static inline double wrap(double a, double b) { return a - 2 * PI * floor_((a + PI - b) / (2 * PI)); }
static inline double cell(s32 row, s32 col) { return geoid[row * GEOID_COLS + col] / 100.0; }

/* Same bilinear interpolation as egm96-universal 1.1.0 (meanSeaLevel). */
EXPORT(geoid_height)
double geoid_height(double lat, double lon) {
    if (!geoid_ready) return NaN;
    const double phi = wrap(lat * (PI / 180), 0);
    if (phi > PI || phi < -PI) return NaN;
    const double lam = wrap(lon * (PI / 180), 0);
    s32 row = (s32)floor_((PI / 2 - phi) / STEP);
    if (row == 720) row = 719;
    if (row < 0 || row > 719) return NaN;
    const s32 row2 = row + 1;
    const s32 col = (s32)floor_(wrap(lam, PI) / STEP);
    const s32 col2 = (col + 1) % GEOID_COLS;
    const double a = cell(row, col), b = cell(row2, col), c = cell(row2, col2), d = cell(row, col2);
    const double west = wrap(col * STEP, 0);
    const double north = PI / 2 - row * STEP;
    const double fx = (lam - west) / STEP, fy = (north - phi) / STEP;
    const double top = a + (d - a) * fx, bottom = b + (c - b) * fx;
    return top + (bottom - top) * fy;
}

/* ---------------------------------------------------------------- FIS-B */

#define UPLINK_ENCODED 552
#define UPLINK_PAYLOAD 432
#define UPLINK_BLOCKS 6

EXPORT(fisb_deinterleave)
void fisb_deinterleave(const u8 *src, u8 *dst) {
    const u32 block_bytes = UPLINK_PAYLOAD / UPLINK_BLOCKS;
    for (u32 block = 0; block < UPLINK_BLOCKS; block++)
        for (u32 i = 0; i < block_bytes; i++)
            dst[block * block_bytes + i] = src[i * UPLINK_BLOCKS + block];
}

static inline s32 hexval(u8 c) {
    if (c >= '0' && c <= '9') return c - '0';
    c |= 0x20;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

EXPORT(fisb_hex_deinterleave)
s32 fisb_hex_deinterleave(const u8 *hex, u8 *dst) {
    u8 tmp[UPLINK_ENCODED];
    for (u32 i = 0; i < UPLINK_ENCODED; i++) {
        const s32 hi = hexval(hex[2 * i]), lo = hexval(hex[2 * i + 1]);
        if (hi < 0 || lo < 0) return 0;
        tmp[i] = (u8)(hi << 4 | lo);
    }
    fisb_deinterleave(tmp, dst);
    return 1;
}

/* Bins of a non-empty global block product (d = product payload, n = its length). */
EXPORT(fisb_grid_rle)
void fisb_grid_rle(u32 product, const u8 *d, u32 n, u8 *bins) {
    for (u32 k = 0; k < 128; k++) bins[k] = 0;
    u32 filled = 0;
    for (u32 i = 3; i < n && filled < 128;) {
        u32 run, value;
        if (product == 63 || product == 64) { run = (d[i] >> 3) + 1; value = d[i] & 0x07; i++; }
        else if (product == 103) { run = (d[i] >> 4) + (d[i] == 0xF8 ? 17 : 1); value = d[i] & 0x07; i++; }
        else if (product == 70 || product == 71) { run = d[i] + 1; value = i + 1 < n ? d[i + 1] : 0; i += 2; }
        else if (d[i] >> 4 == 0x0E) {
            if (i + 1 >= n) break; /* truncated long run: the JS decoder stops here too */
            run = d[i + 1] + 1; value = d[i] & 0x0F; i += 2;
        }
        else { run = (d[i] >> 4) + 1; value = d[i] & 0x0F; i++; }
        const u32 end = filled + run < 128 ? filled + run : 128;
        for (u32 k = filled; k < end; k++) bins[k] = (u8)value;
        filled += run;
    }
}
