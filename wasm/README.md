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
