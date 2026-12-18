'use strict';
// Loader and thin wrappers for tar1090.wasm (source: wasm/tar1090.c).
// Every wrapper returns null when WebAssembly is unavailable or not loaded yet,
// and callers then use their existing JavaScript code path.
(function (root) {
    // Field order of bincraft_decode's output; keep in sync with the enum in tar1090.c.
    const BC = {};
    ['HEX', 'TILDE', 'SEEN', 'SEEN_POS', 'LON', 'LAT', 'BARO_RATE', 'GEOM_RATE',
        'ALT_BARO', 'ALT_GEOM', 'MCP', 'FMS', 'QNH', 'NAV_HEADING', 'SQUAWK', 'GS',
        'MACH', 'ROLL', 'TRACK', 'TRACK_RATE', 'MAG_HEADING', 'TRUE_HEADING', 'WD', 'WS',
        'OAT', 'TAT', 'TAS', 'IAS', 'RC', 'MESSAGES', 'CATEGORY', 'NIC',
        'NAV_MODES', 'EMERGENCY', 'TYPE', 'AIRGROUND', 'NAV_ALT_SRC', 'SIL_TYPE', 'ADSB_V', 'ADSR_V',
        'TISB_V', 'NAC_P', 'NAC_V', 'SIL', 'GVA', 'SDA', 'NIC_A', 'NIC_C',
        'NIC_BARO', 'ALERT1', 'SPI', 'FLIGHT_VALID', 'DBFLAGS', 'RECEIVERS', 'RSSI_RAW', 'EXTRA_FLAGS',
        'CALC_TRACK', 'RID'].forEach((name, i) => { BC[name] = i; });
    const BC_FIELDS = Object.keys(BC).length;

    const W = { ready: false, geoidReady: false, BC, BC_FIELDS, exports: null, error: null };
    let ex = null, u8 = null, f64 = null, loading = null, geoidLoading = null;

    // Views must be refreshed whenever memory.grow has detached the old buffer.
    function views() {
        if (!u8 || u8.buffer !== ex.memory.buffer) {
            u8 = new Uint8Array(ex.memory.buffer);
            f64 = new Float64Array(ex.memory.buffer);
        }
    }

    function instantiate(source) {
        const fetchIt = () => fetch(source).then((r) => {
            if (!r.ok) throw new Error('HTTP ' + r.status + ' for ' + source);
            return r;
        });
        // instantiateStreaming needs the application/wasm MIME type; fall back otherwise.
        if (WebAssembly.instantiateStreaming) {
            return WebAssembly.instantiateStreaming(fetchIt(), {})
                .catch(() => fetchIt().then((r) => r.arrayBuffer()).then((b) => WebAssembly.instantiate(b, {})));
        }
        return fetchIt().then((r) => r.arrayBuffer()).then((b) => WebAssembly.instantiate(b, {}));
    }

    /** Loads the module from a URL, or synchronously from bytes (Node, tests). */
    W.load = function (source) {
        if (loading) return loading;
        if (typeof WebAssembly !== 'object') {
            W.error = new Error('WebAssembly unavailable');
            return (loading = Promise.resolve(false));
        }
        if (typeof source !== 'string') {
            setInstance(new WebAssembly.Instance(new WebAssembly.Module(source), {}));
            return (loading = Promise.resolve(true));
        }
        loading = instantiate(source).then((result) => { setInstance(result.instance); return true; })
            .catch((e) => { W.error = e; console.warn('tar1090.wasm unavailable, using JavaScript fallbacks:', e); return false; });
        return loading;
    };

    function setInstance(instance) {
        ex = W.exports = instance.exports;
        if (ex.bincraft_fields() !== BC_FIELDS) throw new Error('tar1090.wasm field layout mismatch');
        W.ready = true;
    }

    function scratch(size) {
        const p = ex.scratch(size);
        if (!p) throw new Error('tar1090.wasm out of memory');
        views();
        return p;
    }

    /**
     * Decodes the aircraft records of a binCraft ArrayBuffer.
     * Returns {count, out, base} where out[base + i * BC_FIELDS + BC.X] is field X of
     * aircraft i (NaN = absent), or null to request the JavaScript decoder.
     * out is only valid until the next call into the module.
     */
    W.decodeBinCraft = function (buffer, nogpsOnly) {
        if (!W.ready) return null;
        const len = buffer.byteLength;
        const outBytes = Math.ceil(len / 108) * BC_FIELDS * 8;
        const inSize = (len + 7) & ~7;
        const p = scratch(inSize + outBytes);
        u8.set(new Uint8Array(buffer), p);
        const count = ex.bincraft_decode(p, len, p + inSize, nogpsOnly ? 1 : 0);
        if (count < 0) return null;
        views();
        return { count, out: f64, base: (p + inSize) >> 3 };
    };

    /** Fetches and unpacks egm96.bin. Resolves true when geoidHeight is usable. */
    W.loadGeoid = function (source) {
        if (geoidLoading) return geoidLoading;
        geoidLoading = W.load(W.src || 'tar1090.wasm').then((ok) => {
            if (!ok) return false;
            const bytes = typeof source === 'string'
                ? fetch(source).then((r) => { if (!r.ok) throw new Error('HTTP ' + r.status); return r.arrayBuffer(); })
                : Promise.resolve(source);
            return bytes.then((buf) => {
                if (!ex.geoid_alloc()) throw new Error('tar1090.wasm out of memory');
                const p = scratch(buf.byteLength);
                u8.set(new Uint8Array(buf), p);
                if (!ex.geoid_decode(p, buf.byteLength)) throw new Error('corrupt EGM96 grid');
                W.geoidReady = true;
                return true;
            });
        }).catch((e) => { console.warn('EGM96 geoid unavailable:', e); geoidLoading = null; return false; });
        return geoidLoading;
    };

    /** EGM96 geoid height in metres, or NaN when the grid is not loaded. */
    W.geoidHeight = (lat, lon) => (W.geoidReady ? ex.geoid_height(lat, lon) : NaN);

    /** Drop-in replacement for the egm96-universal API used by script.js. */
    W.egm96 = {
        meanSeaLevel: (lat, lon) => W.geoidHeight(lat, lon),
        ellipsoidToEgm96: (lat, lon, h) => h - W.geoidHeight(lat, lon),
        egm96ToEllipsoid: (lat, lon, h) => h + W.geoidHeight(lat, lon),
    };

    const UPLINK_ENCODED = 552, UPLINK_PAYLOAD = 432;

    /** 552 interleaved bytes -> new 432-byte payload, or null. */
    W.deinterleave = function (src) {
        if (!W.ready) return null;
        const p = scratch(UPLINK_ENCODED + UPLINK_PAYLOAD);
        u8.set(src.subarray(0, UPLINK_ENCODED), p);
        ex.fisb_deinterleave(p, p + UPLINK_ENCODED);
        return u8.slice(p + UPLINK_ENCODED, p + UPLINK_ENCODED + UPLINK_PAYLOAD);
    };

    /** 1104 hex characters -> new 432-byte payload; null when not loaded or not hex. */
    W.hexDeinterleave = function (hex) {
        if (!W.ready || hex.length < UPLINK_ENCODED * 2) return null;
        const p = scratch(UPLINK_ENCODED * 2 + UPLINK_PAYLOAD);
        for (let i = 0; i < UPLINK_ENCODED * 2; i++) u8[p + i] = hex.charCodeAt(i) & 0xff;
        if (!ex.fisb_hex_deinterleave(p, p + UPLINK_ENCODED * 2)) return null;
        return u8.slice(p + UPLINK_ENCODED * 2, p + UPLINK_ENCODED * 2 + UPLINK_PAYLOAD);
    };

    /** Run-length bins (new Uint8Array(128)) of a non-empty global block product, or null. */
    W.gridRle = function (productId, d) {
        if (!W.ready) return null;
        const p = scratch(d.length + 128);
        u8.set(d, p);
        ex.fisb_grid_rle(productId, p, d.length, p + d.length);
        return u8.slice(p + d.length, p + d.length + 128);
    };

    root.TarWasm = W;
    if (typeof module !== 'undefined' && module.exports) module.exports = W;
    // In the browser start loading right away; wasmSrc can be rewritten by cachebust.sh.
    else if (typeof fetch === 'function') {
        W.src = typeof wasmSrc === 'string' ? wasmSrc : 'tar1090.wasm';
        W.load(W.src);
    }
})(typeof globalThis !== 'undefined' ? globalThis : this);
