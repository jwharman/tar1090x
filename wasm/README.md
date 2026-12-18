# tar1090 WebAssembly core

`tar1090.c` is compiled to `html/tar1090.wasm` (about 6 KB, no imports, no
Emscripten runtime). `html/wasm.js` loads it and wraps each export. Every caller
keeps its JavaScript code path as a fallback, so browsers without WebAssembly,
or a server that fails to serve the file, behave exactly as before.

| Work | WebAssembly export | Used by | Fallback |
| --- | --- | --- | --- |
| binCraft aircraft records | `bincraft_decode` | `wqi()` in `formatter.js`, for messages with 1500+ aircraft | `wqiJs()` |
| EGM96 geoid height | `geoid_decode`, `geoid_height` | `loadEGM()` in `script.js` | `libs/egm96-universal-1.1.0.min.js` |
| UAT uplink de-interleave and hex parsing | `fisb_deinterleave`, `fisb_hex_deinterleave` | `Fisb.deinterleave` | JS loop |
| FIS-B global block run-length decoding | `fisb_grid_rle` | `decodeGrid` in `fisb.js` | JS loop |

## Building

```sh
wasm/build.sh                      # needs clang with the wasm32 target and wasm-ld
REBUILD_GEOID=1 wasm/build.sh      # also regenerate html/egm96.bin (needs node)
node tests/test_wasm.js            # WebAssembly results must equal the JavaScript ones
```

The built `html/tar1090.wasm` and `html/egm96.bin` are committed, so installing
tar1090 does not need a compiler.

## What changed for resources

- EGM96 conversion used to load a 2.77 MB script holding the grid as base64
  (1.9 MB gzipped), then decode it into a JavaScript string and typed array.
  `egm96.bin` holds the same grid, lossless, as 1.06 MB of second-order deltas
  (630 KB gzipped) unpacked straight into WebAssembly memory.
- binCraft decoding no longer creates five typed-array views per aircraft; the
  WebAssembly pass itself takes about 1.6 ms for 10,000 aircraft. Building the
  JavaScript aircraft objects still dominates, so a full decode of 10,000
  aircraft went from about 60 ms to 53 ms in Node 22. Below 1500 aircraft the
  copy into WebAssembly memory costs more than it saves, so small feeders keep
  the JavaScript decoder.
- The FIS-B console runs one 1 s timer instead of four and skips display work
  while its tab is hidden; the FIS-B map controls also skip redraws when hidden.

## Server MIME type

`application/wasm` lets browsers compile while downloading. `nginx.conf` and
`88-tar1090.conf` set it; with any other type `wasm.js` falls back to a normal
download and compile.

## Why the rest stays JavaScript

The map (OpenLayers), the tables and settings (jQuery/DOM) and the aircraft
objects all live in JavaScript. WebAssembly cannot touch the DOM, and every
crossing costs a copy, so it only pays off for byte-level number crunching like
the routines above.

# WebAssembly plotter (the default page)

`html/index.html` is now a map written entirely in WebAssembly:
`plotter/plotter.c` builds `html/plotter.wasm` (about 360 KB, 140 KB gzipped),
which draws everything into an RGBA framebuffer itself. The previous OpenLayers
interface is unchanged at `html/classic.html`, linked from the plotter's
toolbar.

What runs in WebAssembly:

| Part | Source |
| --- | --- |
| Base map: land, lakes, coastlines, country and state borders, US ARTCC boundaries, city and airport labels with collision avoidance | `plotter/map.h`, data in `html/basemap.bin` |
| Web Mercator view, pan, wheel and pinch zoom, double-click zoom | `plotter/plotter.c` |
| `data/aircraft.json` and `data/receiver.json` parsing, refresh scheduling, dead reckoning between updates | `plotter/aircraft.h`, `plotter/json.h` |
| Aircraft database walk (`db-*/<prefix>.js`, `icao_aircraft_types2.js`) | `plotter/aircraft.h` |
| tar1090's 92 aircraft icons, chosen by type, type description and category like `getBaseMarker()`, coloured by altitude like `ColorByAlt` | `plotter/icons_data.h` from `markers.js` |
| Anti-aliased rasterizer (polygons, strokes, discs) and text | `plotter/raster.h`, glyphs in `plotter/font_data.h` |
| Range rings, receiver, trails, labels, info panel, toolbar, scale bar, altitude legend, TIS-B outline (pink) and source key | `plotter/plotter.c` |

The JavaScript in `index.html` is only the loader that browsers require: it
instantiates the module, forwards pointer, wheel and key events, copies the
framebuffer to the canvas, and performs the fetches the module asks for. The
module imports four functions: `fetch`, `log`, `cursor` and `open`.

Keys: `+`/`-` zoom, arrows pan, `L` labels, `T` all trails, `B` show/hide TIS-B, `H` home,
`N` select the aircraft nearest the centre, `Esc` deselect, `F2` icon test sheet.

## Building the plotter

The generated inputs are committed, so `wasm/build.sh` only needs clang.
To regenerate them:

```sh
node wasm/pack-icons.js                       # html/markers.js -> plotter/icons_data.h
python wasm/pack-font.py DejaVuSans.ttf DejaVuSans-Bold.ttf   # Pillow -> plotter/font_data.h
node wasm/pack-basemap.js <natural-earth-geojson-dir>          # -> html/basemap.bin
```

`pack-basemap.js` reads these files from
https://github.com/nvkelso/natural-earth-vector/tree/master/geojson (public
domain): `ne_110m_land`, `ne_50m_land`, `ne_50m_lakes`,
`ne_50m_admin_0_boundary_lines_land`, `ne_50m_admin_1_states_provinces_lines`,
`ne_10m_populated_places_simple`, `ne_10m_airports`, plus
`html/geojson/US_ARTCC_boundaries.geojson`.

## Testing the plotter

```sh
node tests/test_plotter.js                                   # synthetic data, no network
node tests/render_plotter.js out.png https://host/tar1090/   # live render to a PNG
```

Rendering cost at 1920x1080: about 1 ms for an aircraft-only frame and about
22 ms when the base map is redrawn (pan and zoom). Edges add signed coverage to
an accumulation buffer and a per-row bitset of touched cells lets the resolve
skip untouched runs, so line layers cost their length rather than the screen.

Known limits: the base map is drawn once, so a view that crosses the
antimeridian shows ocean on one side; there is no aircraft table or settings
page yet (use the classic map for those).
