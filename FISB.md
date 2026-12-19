# UAT/FIS-B layers

tar1090 can display weather and aeronautical products received over 978 MHz UAT
by an ADSBee feeding readsbee. The feature is optional and disabled by default.
It does not call an internet weather API.

Individual overlay layers are provided for:

- METAR
- TAF
- PIREP
- NOTAM
- TFR
- SIGMET
- AIRMET and G-AIRMET
- CWA
- SUA
- winds aloft
- NEXRAD radar
- lightning
- cloud tops
- icing, with altitude selection
- turbulence, with altitude selection
- FIS-B ground stations

## Data source

The UI expects an EventSource stream at `/fisb/events`. Each event is JSON:

```json
{"hex":"<1104 lowercase hex characters>","received_ms":1700000000000,"rssi_dbfs":-42.5}
```

`hex` is one 552-byte encoded UAT ground uplink in dump978 order. The companion
in the readsbeex repository accepts readsbee's `uat_replay_out` connector on
loopback and provides this stream. Product decoding, assembly and expiry happen
in the browser.

Enable the UI in `html/config.js`:

```js
FisbEnabled = true;
FisbEventsUrl = "/fisb/events";
```

All FIS-B layers start hidden. Their visibility and the selected icing/
turbulence altitude are stored in browser local storage. They appear together
under **FIS-B / UAT weather** in tar1090's Map Layers control.

Hovering a METAR or TAF station displays all currently received METAR and TAF
text for that station. Clicking pins the details until another map click.
Station interaction uses a generous screen-space hit radius so text-only symbols
remain selectable with tar1090's compact canvas renderer.
Map-dependent controls attach after tar1090 finishes creating `OLMap`; product
decoding can begin earlier while the main interface is still initializing.
An on-map **FIS-B legend** button opens a detailed interpretation guide for the
station symbols, advisory outlines, flight categories, gridded weather colors,
altitude selection, product availability, and operational limitations. Hovering
each FIS-B entry in the Map Layers menu displays a concise product explanation.

The companion `fisb-console.html` page displays the decoded stream as it arrives,
labels cached replay separately from live messages, and maintains current-state
lists for observations, advisories, gridded products, and ground stations.

## WebAssembly map

The default page (the WebAssembly map, `index.html`) uses the same setting and
stream: with `FisbEnabled = true` it decodes the uplinks in WebAssembly and
draws them itself, with layer options and a dark map. See
[wasm/README.md](wasm/README.md#fis-b-weather-uat).

## Weather in replay

The WebAssembly map keeps the last 30 product times of each gridded layer.
During traffic replay the weather shows the frame that was live at the replay
time, back as far as those frames reach (about 75 minutes of regional NEXRAD).
The bridge replays the last hour of uplinks to each new page, so a page opened
now can show the weather for most of the last hour.

## Smooth live movement

The readsbeex branch optionally interpolates only the displayed aircraft marker
between live receiver updates. Received coordinates, timestamps, and tracks are
not modified, and large position jumps snap immediately. Configure it with
`SmoothMovementEnabled`, `SmoothMovementDuration`, and `SmoothMovementMaxJumpNm`
in `html/config.js`.

Area products use closed outlines and gridded products use colored stripes.
This is compatible with tar1090's compact OpenLayers build, which intentionally
does not export polygon geometry.

## Reverse proxy

The readsbee bridge listens on `127.0.0.1:30979` by default. For lighttpd,
enable `mod_proxy` and add:

```lighttpd
$HTTP["url"] =~ "^/fisb/(events|healthz)$" {
    proxy.server = ( "" => (( "host" => "127.0.0.1", "port" => 30979 )))
}
```

For nginx:

```nginx
location ~ ^/fisb/(events|healthz)$ {
    proxy_pass http://127.0.0.1:30979;
    proxy_http_version 1.1;
    proxy_buffering off;
    proxy_cache off;
    proxy_read_timeout 1h;
}
```

The bridge accepts both the prefixed paths above and bare `/events` and
`/healthz` paths.

## Tests

```sh
node --check html/fisb.js
node --check html/fisbLayers.js
node tests/test_fisb_decoder.js
node tests/test_fisb_layers.js
node tests/test_fisb_wasm.js
```

## Safe deployment

Deploy the optional browser assets without replacing tar1090's generated,
cache-busted core files:

```sh
sudo ./deploy-fisb.sh ./html /usr/local/share/tar1090/html https://example.test/fisb/healthz
```

The command validates all JavaScript first when Node is installed, snapshots the files it will replace,
checks the lighttpd configuration when available, optionally probes the FIS-B
health endpoint, and restores the snapshot automatically if validation fails.
It intentionally does not overwrite `index.html`, `early_*.js`, or
`script_*.js`; those files must remain from one matching tar1090 build.

## Source and license

`html/fisb.js` and `html/fisb_stations.js` are extracted verbatim from the
ADSBee 1090 console. See `FISB-VENDORED.md` for provenance. ADSBee is GPL-3.0;
tar1090 is GPL-2.0-or-later, so this combined work is distributed under
GPL-3.0.
