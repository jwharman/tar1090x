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
`plotter/plotter.c` builds `html/plotter.wasm` (about 410 KB),
which draws everything into an RGBA framebuffer itself. The previous OpenLayers
interface is unchanged at `html/classic.html`, linked from the plotter's
toolbar.

What runs in WebAssembly:

| Part | Source |
| --- | --- |
| Base map: land, lakes, coastlines, country and state borders, US ARTCC boundaries, city and airport labels with collision avoidance | `plotter/map.h`, data in `html/basemap.bin` |
| OpenStreetMap detail from zoom 6, worldwide: water, rivers, land cover and land use, protected-area outlines, buildings, runways and taxiways, roads by class with casings, rail; place, water and street names (street and river names follow the road) | `plotter/osm.h`, tiles from the server's `osm/` cache (see below) |
| Web Mercator view, pan, wheel and pinch zoom, double-click zoom | `plotter/plotter.c` |
| `data/aircraft.json` and `data/receiver.json` parsing, refresh scheduling, dead reckoning between updates | `plotter/aircraft.h`, `plotter/json.h` |
| Aircraft database walk (`db-*/<prefix>.js`, `icao_aircraft_types2.js`) | `plotter/aircraft.h` |
| tar1090's 92 aircraft icons, chosen by type, type description and category like `getBaseMarker()`, coloured by altitude like `ColorByAlt` | `plotter/icons_data.h` from `markers.js` |
| Anti-aliased rasterizer (polygons, strokes, discs) and text | `plotter/raster.h`, glyphs in `plotter/font_data.h` |
| Range rings, receiver, trails, labels, info panel, toolbar, scale bar, altitude legend, TIS-B outline (pink) and source key | `plotter/plotter.c` |
| Aircraft list, Options panel, label fields, saved settings | `plotter/sidebar.h`, `plotter/aircraft.h` |
| Trail history at page load, from tar1090's `chunks/` | `plotter/history.h` |
| Flight routes from the route API the classic map uses | `plotter/routes.h` |
| FIS-B weather and notices from 978 MHz UAT: decoder (a C port of `html/fisb.js`) and map layer | `plotter/fisb.h`, `plotter/fisb_draw.h` |
| Dark map and panels | `plotter/plotter.c` (`dark_rect`) |
| Coverage outline, class B/C/D airspace and runways | `plotter/aero.h`, data in `html/aero.bin` |
| Display units | `plotter/units.h` |
| Filters, Find box, watch list and alerts | `plotter/aircraft.h`, `plotter/ui_extra.h` |
| Traffic replay and the statistics series | `plotter/replay.h`, `plotter/ui_extra.h` |
| Weather tied to aircraft (destination METAR, advisories, nearby PIREPs) | `plotter/wxlink.h` |

The JavaScript in `index.html` is only the loader that browsers require: it
instantiates the module, forwards pointer, wheel and key events, copies the
framebuffer to the canvas, and performs the fetches the module asks for. The
module imports seven functions: `fetch`, `post` (route lookups), `log`, `cursor`,
`open`, `store` (keeps the settings line in `localStorage` under `wasm1090`) and
`page` (writes the view into the page URL, shows a browser notification, or asks
to allow them).
The loader also reads `defaults.js` and `config.js`, as the classic map does,
for the route and FIS-B settings, and hands each FIS-B uplink to the module's
`fisb_buf` and `fisb` exports.

The page takes the classic map's position parameters, for example
`index.html?lat=35.4676&lon=-97.5164&zoom=15`. Zoom runs from 2 to 18.

Keys: `+`/`-` zoom, arrows pan, `L` labels, `T` all trails, `B` show/hide TIS-B, `H` home,
`A` aircraft list, `O` options, `F` or `/` find, `R` traffic replay, `S` statistics,
`W` watch the selected aircraft (again to stop), `Page Up`/`Page Down` scroll the list,
`N` select the aircraft nearest the centre, `P` play or pause the weather loop (or the
replay while it is on), `Esc` close the Find box or options, leave the replay, or
deselect (aircraft or FIS-B item), `F2` icon test sheet.

**Home** (and the first view) puts the receiver in the middle of the part of the
map the aircraft list leaves free: left of the list on a wide window, above it on
a phone.

## Shareable links

The address bar follows the map: about a second after the view settles it reads
like `index.html?lat=36.1680&lon=-97.0652&zoom=7.0&icao=a1b2c3&ov=7&fw=481&dk=1&rr=50`,
so a copied link opens the same place, the same selected aircraft (`icao`, selected
and centred once it is received) and the same layers: `ov` coverage outline,
airspace and runways, `fw` the FIS-B layers, `dk` dark map, `rr` range ring
spacing (`ld`, lead lines, is read too). A link's layers win over the settings
saved in that browser for that visit, and are then saved like any change.

## Alerts and watch list

Aircraft squawking 7500 (hijack), 7600 (radio failure) or 7700 (emergency), or
reporting an emergency, get a pulsing red ring on the map and a row in the
**Alerts** panel under the info panel. Aircraft on the watch list get an orange
ring and a row too. Click a row to select and centre it.

To watch an aircraft, select it and press `W` or click **[ Watch ]** in the info
panel: its registration is added (its callsign, or its hex code, when there is
no registration). Typing in the Find box and clicking **+ Watch** adds that text
instead (a callsign, registration or hex code; matched exactly, case ignored).
Options > Alerts shows the list with a **Clear** action, and switches each alert
on or off. **Browser notifications** asks the browser for permission and then
shows a notification once when an alert starts. The list (up to 24 entries) is
kept in the browser.

## Find and filters

**Find** (or `F`, `/`) opens a box under the toolbar. What is typed filters the
map and the list to aircraft whose callsign, registration, hex code, type, type
name, squawk or route contains it, and shows how many match; `Enter` selects and
centres the nearest match, `Backspace` deletes, `Esc` or the x closes the box and
clears the filter. While the box is open, keys type into it rather than acting as
shortcuts.

Options > **Show aircraft** filters by altitude band (all, below 10,000 ft,
10,000 to 30,000 ft, above 30,000 ft, on the ground), by source (ADS-B, MLAT,
Mode S and other; TIS-B keeps its own button) and to military aircraft only (from
the aircraft database). The info panel says **Filtered** while a filter is on.
The selected aircraft is always shown.

## Units

Options > **Units** switches altitude between feet and metres (vertical rate then
in m/s), speed between knots, km/h and mph, and distance between nautical miles,
kilometres and statute miles. Labels, the list, the info panel, tooltips, alerts,
statistics, the scale bar and the range rings (10, 25, 50 or 100 of the chosen
unit) follow. Data stays in feet, knots and nautical miles inside; this is display
only.

## Traffic replay

**Replay** (or `R`) shows the map at an earlier time. Every position from the
trail history loaded at page load (all aircraft in the chunks, also those no
longer received) and from each `aircraft.json` update since is kept, at most one
point every 4 s per aircraft, for as long as the trail history setting reaches
back (at least an hour). The replay starts 15 minutes back. The bar at the bottom
has play/pause (or `P`), a track to click or drag along, the time shown and how
far back it is, the speed (x1, x5, x15, x30, x60, x120; click to change) and
**Live** to leave (or `R`, `Esc`). Aircraft positions are interpolated between
the kept points, with track and speed worked out from them; the selected
aircraft's trail runs up to the replay time. The list, labels, tooltips and
clicks work on the replayed aircraft, which get registration and type from the
aircraft database. With FIS-B on, the radar and other gridded weather show the
loop frame for the replay time. Live data keeps arriving underneath.

## The aircraft's details

Clicking an aircraft opens its details: callsign, address, registration and
type, then everything the receiver gets from it, a line for each kind that it
sends:

- **Route** (from the FAA flight plan with FAA SWIM, marked "(FAA)", else from
  the route lookup); with FAA SWIM the **filed route** as the FAA has it
  (`KBNA.KRSTA4.OLSIE..IIU..HEVAN..BONNT.VEECK5.KORD`, departure and arrival
  procedures included) and the **next fixes** with the FAA's estimated time at
  each (`Next  OLSIE 21:38Z  IIU 21:46Z`). The FAA sends the fixes by name only.
- Altitude and vertical rate, geometric altitude, and what the crew **selected**:
  the altitude (MCP and FMS), heading, altimeter setting (QNH) and autopilot
  modes (AP, VNAV, ALT, APP, LNAV, TCAS).
- Speed and track; **air data**: indicated and true airspeed, Mach; **wind and
  temperatures** (readsb works these out from the air data: wind, OAT, TAT);
  **heading** magnetic and true, roll and turn rate.
- With FAA STDDS terminal data, what the **approach control** has on it: the
  altitude it was assigned, the scratchpad (often the runway or arrival fix
  expected) and whether it is VFR or IFR.
- With FAA TFMS, a red **EDCT** line: the departure time a delay program gave a
  flight still on the ground.
- Squawk, category, emergency; position and distance.
- Where it came from: ADS-B (with its version), ADS-R, TIS-B, MLAT or Mode S,
  signal and age; the position **integrity and accuracy** figures (NIC, NACp,
  NACv, SIL, GVA, SDA, NICbaro, Rc); and which fields came **by TIS-B** or by
  MLAT.

On a phone the accuracy figures, turn rate and QNH are left out, and the
filed route takes at most two lines.

With FAA SWIM, the selected aircraft's **filed route is drawn on the map**: a
gray dashed line from the departure airport to the destination, through the
fixes, airways and procedures of the flight plan, with a small gray triangle at
each fix. From zoom 6.5 the fixes carry their names, and the ones ahead the
FAA's estimated time. The part behind the aircraft is dimmer. Only the selected
aircraft's route is drawn; it goes when you close its details. Controllers'
vectors are not in a flight plan, so near airports the aircraft is often off
the line.

## Weather tied to aircraft

With FIS-B on, the info panel and the tooltip of an aircraft add:

- **Destination** and its flight category (and the METAR, in the info panel),
  when the route lookup gives a destination with a METAR on the uplink;
- **Inside** the SIGMET, AIRMET, G-AIRMET, CWA, TFR or NOTAM areas that contain
  the aircraft, at its altitude where the area gives one;
- **PIREP** rows for pilot reports within 60 nm and 4,000 ft: distance, aircraft
  type, altitude, turbulence and icing (or sky).

## Statistics

**Stats** (or `S`) opens a panel at the bottom left: aircraft and message rate
now; from `data/stats.json` (asked for once a minute while the panel is open) the
positions in the last minute by source, the furthest position in the last minute,
15 minutes and since the decoder started, and how long it has run; the furthest
aircraft seen in this visit; FIS-B uplinks and their rate; how much the replay
holds; and charts of aircraft with positions (from the trail history and live,
up to about the last 8 hours) and messages a second (live, since the page opened).

## Coverage outline, airspace and runways

Options > **Map** has these overlays. Airspace, runways and the FAA layers are
on by default; the others are off until chosen:

- **Coverage outline (24 h)**: readsb's `data/outline.json` (the furthest
  position heard in each direction over the last day), drawn in orange with a
  light fill; asked for again every 10 minutes.
- **Airspace (class B, C, D)**: US class B (solid blue), C (magenta) and D
  (dashed blue) areas from zoom 7, with ceiling/floor labels in hundreds of feet
  ("C 53/SFC") from zoom 8.5.
- **Runways**: runway pavement at its true width from zoom 10 (hard surfaces
  dark, others tan), with the runway numbers at each end from zoom 12.5.
- **Range by altitude band**: the furthest position in each 2-degree direction
  for aircraft below 10,000 ft (orange), 10,000 to 25,000 ft (green) and above
  25,000 ft (blue), so you can see how far low traffic is heard against high
  traffic. With the extras service (extras/README.md) this covers the last
  seven days; without it, the positions the page holds (about an hour),
  updated every minute. The legend shows the three colours while it is on.
- **Terrain relief**: hill shading under the map, lit from the north-west, from
  zoom 4 to 12 (deeper zooms reuse the zoom-12 shading). The tiles come from
  the tile cache service (osm-cache/README.md), which shades the Mapzen
  terrain tiles on the server; without that service the layer has nothing to
  draw. On a high-density screen it is worked out once per 2 x 2 pixels.
- **Obstacles (200 ft and taller)**: towers, buildings, stacks and wind
  turbines from the FAA's Digital Obstacle File, drawn as the chart symbol (an
  inverted V; a red dot on top when it is lit). Shown from zoom 7: 1,000 ft
  and taller first, 500 ft from zoom 8, 300 ft from 9, 200 ft from 10, wind
  turbines from 10.5. One symbol is drawn per 9-pixel square, the tallest
  first, so wind farms do not bury the map. From zoom 11 the height above sea
  level is written beside it, with the height above the ground in brackets,
  where there is room.
- **Aircraft only the aggregator sees**: with the extras service's aggregator
  comparison turned on, aircraft an aggregator has around the receiver that
  this receiver is not hearing, as hollow grey chevrons, moved on by their
  speed and track between updates. Not shown during replay.

Airspace, runways and airports come from `html/aero.bin` (about 1.3 MB, fetched
once the receiver's position is known), built by `wasm/pack-aero.js` from the
FAA's Class Airspace data (FAA Aeronautical Information Services open data) and
the OurAirports runway and airport lists (public domain). Obstacles come from
`html/obstacles.bin` (about 1.6 MB, fetched the first time the layer is drawn
at zoom 7 or closer), built by the same script from the FAA's Digital Obstacle
File (DOF). Both are snapshots: rerun the script after an FAA airspace update
(every 56 days) to refresh them.

## Arrivals and departures

The **Airports** button (or `D`) opens a board of the last hour's arrivals and
departures at airports within about 300 nm of the receiver, busiest first: for
each airport, how many arrived and left, the runways in use (the runway end
used most for landing and for taking off), and its latest six movements with
the time, callsign, type, runway and route. During replay it covers the hour
up to the replay time. Click a row to select that aircraft; the board scrolls
with the wheel or by dragging. When `receiver.json` has no position (a server
that only collects other receivers' feeds), the board covers every airport.

To look at one airport, type while the board is open: an airport code
(`KOKC`, or `OKC` for US airports) or part of its name (`stillw`). The board
then lists the matching airports near the receiver, best match first, with
their distance, even if they had no movements. Enter pins the first match,
or click an airport's heading to pin it. A pinned airport shows alone with up
to 30 movements; it is saved with your settings, so the board opens on it next
time, and it goes into the page link (`?airport=KOKC` opens the board on that
airport). Click the heading again or press Esc to go back to the busiest
airports; Esc once more closes the board. Under the title, **Filter the list:**
**Arrivals**, **Departures**, **Both** or **Off** keeps the aircraft list and the
map to traffic to or from the pinned airport: by the FAA flight plan with FAA
SWIM, else by the looked-up route (a stop in between counts both ways). The
selected aircraft always shows, the info panel says "Filtered: arriving at
KOKC", and the choice is saved; unpinning the airport turns it off. While the board is open, letter and
digit keys type into this search instead of acting as shortcuts (use the
Airports button or Esc to close it).

With FAA SWIM set up in wasm1090-extras (extras/README.md), the board also
shows the landings and take-offs the FAA reported, marked **FAA** with the
FAA's time and runway, including ones this receiver did not hear. When the FAA
and the page saw the same movement, they make one row and the FAA's runway
wins; when the page put the movement at a different airport, the FAA's
airport is used.

With FAA SWIM the board also shows, under each airport's heading, any runway
visual range below 6,000 ft (in red) and the current ATIS: one line, or up to
five when the airport is pinned. The heading counts the flights **due**:
flights in the air planned to land there within two hours, by the FAA's
estimate. A pinned airport lists up to 12 of them under **Arriving next**,
soonest first, with the estimated time, type, distance to go when the
receiver has the aircraft, and route; click one to select it. A flight leaves
the list once it is seen landing there. Under it, **Departing next** lists the
aircraft the tower has cleared to depart (the FAA's tower departure events)
and that have not been seen taking off, with the clearance time, gate,
departure procedure and destination.

A pinned airport also shows its **approaches**: for each runway with aircraft
lined up on it (up to two), a strip from the threshold out to 20 nm with the
aircraft on it, and a row for each with the time to the threshold at its
ground speed, its distance, the gap to the aircraft ahead and its altitude.
An aircraft counts when its track is within 20 degrees of the runway's, it is
within 0.8 nm of the extended centre line (more further out) and no higher
than 400 ft plus 400 ft for each mile out, and it is not climbing.

With the extras service's FAA data (on by default, no account needed), each
airport's ground stops, ground delay programs, delays and closures go under
its heading: red for a ground stop or closure, amber for delays, grey for a
closure to some traffic only.

A **go-around** shows on the board as **G/A** (magenta) and the heading counts
them: an aircraft on final for a runway of 4,000 ft or longer (within
20 degrees and 0.8 nm of the centre line, 0.3 to 6 nm out, under 1,500 ft
above the airport) that climbs 500 ft above the lowest it got, at over
300 ft/min, within 5 minutes and without touching down, having been below
1,000 ft. Its descent is then not counted as an arrival nor its climb as a
departure. Light aircraft, gliders and helicopters are left out: their practice
approaches and touch-and-goes are not go-arounds. The info panel says "Went
around at KOKC runway 17R".

Movements are found in the positions the page holds (the trail history at page
load, then live). An aircraft tracking within 25 degrees of a runway counts as
(where it fits more than one, such as parallel runways, on the one whose centre
line it is closest to):

- an **arrival** when it is descending or touches down, on the extended centre
  line out to 10 nm (the allowed offset widens slowly beyond 2 nm), and no
  higher than a generous 3-degree glide path: 800 ft above the field plus
  318 ft for each mile out;
- a **departure** when it is climbing or lifts off, from the runway to 8 nm
  past its end, below 1,200 ft plus 1,000 ft for each mile past the end, and
  within 20 degrees of the runway heading beyond 3 nm (the allowed offset
  widens as aircraft start turning).

Climb and descent rates are measured over at least 20 seconds, because
altitudes come in 25 ft steps and a level aircraft would otherwise look like
it climbs. These wider limits apply to runways of 4,000 ft and longer, so a
receiver tens of miles away, which first hears aircraft a few miles out and
some thousands of feet up, still sees their movements. At shorter runways an
aircraft must be within 3.5 nm and 1,100 ft (arrivals) or 3 nm and 1,600 ft
(departures), so low flying near private strips is not taken for traffic. The
info panel of an aircraft that landed or took off in the last 20 minutes says
where and on which runway ("Landed at KOKC runway 35R, 4 min ago"). Airports
without runway ends in the OurAirports data, or traffic the receiver cannot
hear low enough, will be missed.

## Airport board page

`board.html?airport=KOKC` (or **Board page** on a pinned airport in the
Airports board) is a page of its own for one airport, made like an airport's
flight information display:

- **Departures** and **Arrivals** boards: time, callsign with the airline,
  destination or origin with the airport's name, type (and its full name and
  the registration when the receiver has the aircraft), gate, runway and
  departure procedure, and a status. A departure goes from Scheduled,
  Departing soon (due within 20 minutes), Cleared (the tower's clearance, with the
  procedure and gate), EDCT (a delay program's departure time, the planned
  time struck through), Delayed, At gate, Taxiing, On runway 17L and Take-off
  roll to Departed (with its altitude and where it is while in range). An
  arrival goes from Scheduled or Expected, En route (distance, altitude,
  speed), Descending, Approach (within 20 nm and 6,000 ft of the field, or
  lined up beyond 8 nm) and Final 17L (distance, time to the threshold) to
  Landing roll, Taxiing in and Arrived; Go-around, Diverted (to another
  airport), Diverted here and Cancelled show too. The last six that left or
  landed stay at the top, above a line. Times are the FAA's estimates and
  actual times, or worked out from the distance and ground speed when the
  receiver has the aircraft; **Local**/**UTC** switches the times.
- **ATIS**: the letter, the wind, visibility, sky, flight category (VFR, MVFR,
  IFR, LIFR from the ceiling and visibility), temperature and altimeter read
  from the ATIS text, and the text itself (click to open it all).
- **Runways**: a diagram of the airport's runways with those in use for
  landing (green), departing (blue) or both (yellow), arrows for the direction
  of use, closed runways struck through, and the head- and crosswind on each
  runway in use. The runways in use come from TFMS's airport configuration,
  else the ATIS ("LDG RWY 17C", "SIMUL VISA RWY 17L AND RWY 17R IN USE",
  "RWY 18L CLSD"), else the runways seen used in the last 30 minutes.
- **Status**: the FAA's ground stops, delay programs, delays and closures,
  TFMS's runway configuration and rates, low runway visual range, and how
  many flights have an EDCT.
- **Movements**: a timeline from two hours back to an hour ahead, with each
  departure above the line and each arrival below (filled when it happened,
  outlined when expected) and go-arounds on it.
- **Surface**: the plotter itself, as a map only (`embed=1`: no toolbar,
  list or panels, just the zoom buttons), on the airport with its runways
  and taxiways from OpenStreetMap and the aircraft on it. **Airport**,
  **Pattern** and **Approaches** zoom out step by step.
- **Arrival sequence** (where the FAA's TBFM meters arrivals): a lane for each
  runway, 5 minutes back to 40 ahead, with each arrival at its scheduled landing
  time, a line back to TBFM's estimate, and its colour by the delay TBFM gives it
  (green under a minute, amber under 5, red more; grey with no schedule). Click
  one to select it.
- **Predicted runway**: an arrival on its way in that is not lined up yet and has
  no runway from TBFM gets one, shown in grey with a question mark ("17L?"): of the
  landing runways in use (TFMS, the ATIS, or the last 30 minutes), the one whose
  final it is nearest the start of, which puts it on its own side of parallel
  runways. Only light aircraft are given a crosswind runway. Its landing time is
  worked out along that way in: to a point 10 nm out on the final, then down the
  final at 140 kt ("predicted 17L" under the time).
- **Final approach**: a strip for each runway with aircraft lined up on it
  (as on the Airports board, for up to four runways), with the time to the
  threshold and the gap to the aircraft ahead.
- **On the ground**: aircraft within 3 nm of the airport on the ground, on a
  runway first (and which way they face), then taxiing, then parked.

Click a row anywhere to select the aircraft: the map centres on it and the
**Selected** card shows its airline, registration, type, FAA flight plan and
times, gate, procedure, altitude, speed and distance, with a link to the
main map. Clicking an aircraft on the map selects it on the page too.

The page runs the same `plotter.wasm`; its exports `board_json`, `ap_names`,
`select_hex` and `view_to` (`plotter/boardpage.h`) hand it the airport and its
runways, the movements found in the positions, the aircraft on final, and the
aircraft near the airport or flying to or from it. It reads the FAA data from
the same `extras/flights.json` download the module asks for, and
`extras/faa.json`. Without the extras service it shows what the receiver saw.

At airports with surface radar (ASDE-X or ASSC), the extras service's
`extras/surface.json` adds what the FAA's radar sees: zoomed in (from zoom
11), the map, the main one too, draws those aircraft in teal where the
receiver does not hear them (`plotter/surface.h`, asked for every 3 s while
one is in view), and the page lists them **FAA** on the ground, with their
taxi and runway status. A receiver rarely hears aircraft on the ground at an
airport more than a few miles away; this fills them in.

Below them, **On the ground** also lists the aircraft that landed in the last
12 hours and were not seen leaving since (no departure under the same
callsign or address, not seen in the air): most likely still parked there
with the transponder off. Each says how long ago it landed, and, when the
FAA has the same aircraft's next flight, that flight, its time and gate.
Without an airport in the link it opens on the airport chosen last, else the
busiest one near the receiver. Its map settings are kept apart from the main
map's.

### Replay

**Replay** on the board page shows the same page at an earlier time
(`board.html?airport=KDFW&t=<Unix time>`; the address follows, so a moment can
be linked to). The bar steps by 10 minutes, an hour or a day, plays at 1 to 300
times real speed, and has a date and time box and a slider over the day; a
click on the timeline goes there too. In the flight log, the time of a movement
opens the airport's board a minute before it. **Live** goes back.

- **Departures, arrivals and go-arounds**, the **ATIS**, the **runways** in use
  and the **FAA delays** come from the flight log of the extras service, for as
  long as it keeps them (`LOG_DAYS`). Flights still to come at that moment are
  listed at the time they then left ("leaves") or landed ("lands"), not at the
  FAA's estimate of the day.
- **The surface map**, final approach, aircraft on the ground and the positions
  on the boards come from tar1090's history (`chunks/`), so they go back
  `PTRACKS` hours in `/etc/default/tar1090` (8 unless changed), or
  `HISTORY_SIZE` x `INTERVAL` seconds if that is longer. Raising `PTRACKS`
  does not make the map load more when it opens. The page loads
  45 minutes before the time shown to 20 after, and more ahead while playing.
  Before the history begins, the map says so and the rest still works. Without
  the extras service, the boards show what is found in these positions.
- Not kept, so not shown: flight plans and their estimates, cancellations,
  diversions, gates, clearances, TBFM metering, traffic management, and the
  FAA's surface radar.

The page moves the clock (`replay_at`) and hands the module the history chunks
itself (`replay_feed`, `replay_clear`; `plotter/boardpage.h`).

## Flight log page

`log.html` searches the flight log the extras service keeps
([extras/README.md](../extras/README.md), "Flight log"): **Flights heard here**
and **Arrivals and departures**, by callsign or airline name, type ("A380",
"737", `B738`), registration, airport, runway and dates. Above the list are
counts by day, airline, type, airport, runway and route; each is a link that
narrows the search. The search is the page's address, so it can be bookmarked.
It opens from **Log** on an airport's board page (that airport's movements) and
from the "Seen here ... [ Log ]" line in an aircraft's details (all of that
aircraft's flights).

## Altitude profile

Trails were already coloured by altitude. With an aircraft selected, a chart
at the bottom left shows its altitude (in the altitude colours) and ground
speed (grey) over the time the page holds for it. During replay a line marks
the replay time. Click or drag in the chart to replay from that moment (the
replay starts if it is off). It is hidden on phones and when it would cover
the info panel.

## Interesting aircraft and "Seen today"

Options > **Show aircraft** > **Highlight interesting aircraft** (on by
default) puts a small gold star by aircraft that are military or noted in the
aircraft database, helicopters, at 50,000 ft or above, at 650 kt or faster,
or (from the extras service) of a type rarely seen here or seen here for the
first time. The info panel and the hover tooltip say why.

Two kinds get a ring around the icon instead of a star:

- **Holding or circling** (sky blue): in the last 8 minutes the aircraft
  turned the same way through at least 340 degrees, over at least 3 minutes,
  inside 15 nm, at 2,000 ft or higher (helicopters are left out). A racetrack
  hold turns 360 degrees every 4 to 6 minutes; vectors onto an approach turn
  less, and S-turns cancel out. It is worked out from live positions, so it
  shows after 3 minutes of circling and not during replay.
- **Diverting** (orange): with FAA SWIM in wasm1090-extras, the FAA gave the
  flight a new destination while it was in the air.
- **Inside a TFR** (red), or **heading into a TFR** within 2 minutes at its
  track and speed (dashed red): with the extras service's FAA data, the
  aircraft is in a temporary flight restriction in force and between its
  floor and ceiling. Not during replay.
- **Went around** (magenta), for 10 minutes after a go-around.
- **Off its filed route** (yellow): with FAA SWIM, more than 40 nm from the
  line of the route it filed, through its fixes, airways and procedures (the
  service works this out for every aircraft from the route placed on the map),
  while more than 40 nm from both ends of it. An airway dogleg is not "off
  route". For a flight whose route could not be placed: more than 60 nm (or
  15% of the route's length, if more) to the side of the great circle from its
  origin to its destination, or over 40 nm beyond either end. The info panel
  says by how much.
- **Low, far from an airport** (yellow): a large aircraft (category A3 to A5,
  or medium or heavy wake class) below 5,000 ft descending at 500 ft/min or
  more, with no airport with a runway of 5,000 ft or longer within 20 nm.
- **Loitering** (green): survey, photo or patrol flights. For 30 minutes or
  more it stayed within 10 nm of one point, flew at least 30 nm doing it, kept
  within 1,500 ft of one altitude, away from runways of 2,000 ft or more. The
  info panel says "Loitering: 42 min within 7 nm". Holding is shown as such
  instead.

## Emergencies

An aircraft squawking 7500, 7600 or 7700, or with an emergency status, gets a
dashed red line on the map to the nearest airport it could use (a runway of
5,000 ft or longer for a large aircraft, 3,000 ft for others), labelled with
the distance. Its details list the three nearest with distance, bearing and
longest runway, and, with FAA SWIM, the route filed with the FAA.

## FAA TFRs and airport delays

With the extras service (extras/README.md), Options > Map > **FAA TFRs and
airport delays** (on by default) draws temporary flight restrictions in force
in red and those starting within 24 hours dashed in orange, labelled with
their type ("TFR VIP") from zoom 6.5. Airports with a ground stop, ground delay
program, delays or a closure get a red or amber badge from zoom 5 (labelled
"GROUND STOP", "GROUND DELAY", "DELAYS" or "CLOSED" from zoom 7). Hovering a
TFR or a badge shows the details: the TFR's altitudes, times and NOTAM text,
or the airport's delays; clicking opens them in full in the panel under the
info panel (Esc closes it). The page fetches `extras/faa.json` every 5 minutes.

## Flight history

With the extras service, the selected aircraft's details end with its flights
at this receiver: "Seen here: 12 flights in 30 days" and the latest four
(two on a phone), each with its date and times, callsign and, with FAA SWIM,
its origin and destination. The page fetches `extras/history/<xx>.json` (by
the first two characters of the hex address) when an aircraft is selected.

The statistics panel has a **Seen today** tab: the number of aircraft seen
since midnight, the most common types and operators (from the first three
letters of airline callsigns), and the interesting aircraft with the time each
was first noticed. With the extras service the counts cover the whole day;
without it, this visit.

## Grouping when zoomed out

Options > **Show aircraft** > **Group when zoomed out** (off by
default): below zoom 6.5, three or more aircraft within 30 pixels of each
other are drawn as one circle with their number, in the colour of the highest.
The selected aircraft and alerting aircraft are never grouped. Click a group to
zoom in on it. Whether it is on or not, aircraft labels that would overlap one already
drawn are left out (the selected aircraft's label always shows), which keeps
busy areas readable and drawing fast on large screens.

## Install as an app

The page has a web app manifest (`manifest.json`) and a service worker
(`sw.js`), so Chrome, Edge and Safari offer to install it (Install in the
address bar or menu, or Add to Home Screen on a phone). It then opens in its own
window. Once installed it opens without a network: the page, the WebAssembly
module, the base map, airspace, obstacles and aircraft database come from its
cache, and map and terrain tiles you have viewed are kept (up to 3,000). Live
data (`data/`, `chunks/`, `extras/`, `fisb/`) always comes from the network, so
offline it shows the map without aircraft. The service worker needs HTTPS (or
localhost). `sw.js` and `manifest.json` keep their names (they are not in
`cachebust.list`); the cache names in `sw.js` start with a version, and
changing it clears the old caches.

## Phones and touch screens

On a window narrower than 700 CSS pixels the toolbar wraps onto more rows, the
info panel sits under it and shortens, the aircraft list runs along the lower half
of the screen at full width, and Options is one column that scrolls (drag or
wheel). A selected aircraft's details take the list's place along the bottom,
so the map above stays clear and the aircraft is centred in it; tap the map
(or press Esc) to close them and bring the list back. The replay and weather
bars sit below the list, the details and the Airports board instead of over
them, the board cuts text that would run past its edge, the map credits
shorten, and on a touch screen the + and - buttons go (pinch to zoom). Touch screens have no hover, so the first tap on an aircraft, a METAR
station, a PIREP or a ground station shows its tooltip (it follows the aircraft),
and a second tap selects it and opens the details. Drag pans, two fingers pinch
zoom, and the list and Options scroll by dragging.

## Aircraft list, labels and options

**List** (or `A`) shows every aircraft received in the last minute: callsign,
registration, type, route, altitude, speed, track, vertical rate, distance from
the receiver, squawk and seconds since the last message. A colour chip shows
the altitude colour; aircraft without a position are grey, TIS-B targets pink
and emergency squawks red. Click a column title to sort by it (again to reverse),
click a row to select the aircraft and centre it beside the list. The wheel, a
drag or `Page Up`/`Page Down` scroll the list. On narrow windows the list starts
closed and drops columns to fit. Options, **Aircraft list columns**, hides or
shows each column but the callsign; the choice is saved, and a list sorted by a
column you hide goes back to sorting by callsign.

**Options** (or `O`) chooses:

- when labels show: automatically from zoom 8.5, always, or never;
- the label fields: callsign, registration, type (first line), altitude, speed,
  vertical rate (shown when climbing or descending), track, squawk (second line)
  and route (third line); callsign, type, altitude, speed and route by default;
- whether to look up flight routes (off by default);
- how much trail history to load when the page opens: off, 30 minutes, 1 hour
  (default) or 2 hours.

These and the Labels, Trails, TIS-B and List buttons and the sort order are
kept in the browser for the next visit.

## FIS-B weather (UAT)

With `FisbEnabled = true` in `config.js` (and `FisbEventsUrl`, by default
`/fisb/events`), the loader opens the readsbee bridge's event stream described
in [FISB.md](../FISB.md) and passes each uplink to the module, which decodes it
in C: a port of `html/fisb.js` that keeps the same products (the tests compare
the two). The bridge first replays the uplinks it has cached (an hour by
default), so the weather shows as soon as the page opens. Station and navaid
positions come from `fisb_stations.js`.

The second column of Options chooses what is drawn (METAR / TAF stations,
PIREPs and ground stations by default):

- **METAR / TAF stations**: a dot coloured by flight category (VFR green, MVFR
  blue, IFR red, LIFR magenta, grey when unknown); a small grey dot for a TAF
  without a METAR.
- **Pilot reports (PIREP)**: a diamond coloured by the worst turbulence or icing
  reported (none blue-grey, light yellow, moderate orange, severe red), larger
  for urgent reports, placed from the report's `/OV` location.
- **NOTAM, TFR, AIRMET, SIGMET**: outlines of NOTAMs, TFRs, AIRMETs, SIGMETs,
  CWAs, SUAs and graphical AIRMETs, faint when not active yet.
- **NEXRAD radar** (regional over CONUS), **Lightning**, **Cloud tops**, **Icing**
  and **Turbulence**, the last two at the level chosen below them (2,000 to
  24,000 ft).
- **Ground stations**: the FIS-B transmitters heard.

Stations, PIREPs, advisories, radar and ground stations are on for a new
visitor; the choice is kept in the browser. Click a station for its METAR, TAF
and winds aloft, a PIREP for the decoded report, a ground station for its
uplinks, or inside an advisory area for every notice covering that point; `Esc`
or a click elsewhere closes it. A station that is an airport has an **Airport
page** button under its weather, which opens the airport's board page
(`board.html`) in a new tab. The info panel counts METARs, PIREPs and notices
and shows the newest radar time. Nothing here comes from an internet weather
service, and it is for situational awareness, not flight planning.

### Weather loop

The map keeps the last 30 product times of each gridded layer (radar,
lightning, cloud tops, icing, turbulence), so they can be played as a loop.
The loop plays the newest 16. During traffic replay the weather follows the
replay clock: it shows the frame that was live at the replay time, as far back
as the kept frames reach (about 75 minutes of regional radar).
When a gridded layer is on and there are at least two frames, a bar above the
altitude legend shows a dot per frame (up to 16, the product times of the
layers switched on), the frame's UTC time and a play button (or `P`). Playing
steps through the frames oldest first, 0.6 s each, and holds the newest, which
is live, for 1.5 s. Click a dot to stop on that frame; click the newest dot to
go back to live. A frame shows each block as it was at that time, so it is what
the live map showed then. Only the weather is redrawn for each frame: the map
under it is kept, so playing costs little.

The weather is live: every uplink is decoded as it arrives, and the map redraws
the weather at most every 2 seconds when something new came in. Regional NEXRAD
arrives about every 2.5 minutes over the air, CONUS NEXRAD about every 15.

## Lead lines

**Lead lines (dotted)** in Options draws a dotted line from each airborne
aircraft to where it will be in 30 seconds, 1, 2 or 3 minutes at its current
ground speed and track, in the aircraft's altitude colour with a larger dot at
the end. Off by default; the choice is kept in the browser.

## Hover tooltips

Resting the mouse pointer on an aircraft shows a tooltip beside it: callsign,
type and registration, the full type name, altitude and vertical rate, speed,
track and squawk, the route when known, the source (ADS-B, MLAT, TIS-B, Mode S)
and the distance from the receiver. On a METAR / TAF station it shows the
station, its flight category and the METAR and TAF text; on a PIREP the decoded
report (location, time, altitude, aircraft type, sky, weather, temperature,
wind, turbulence, icing, remarks); on a FIS-B ground station its uplinks.
Longer text is cut at 14 lines; a click opens the whole of it (and winds aloft
for a station, the raw report for a PIREP). The selected aircraft or item gets
no tooltip, since the panel shows it already. On touch screens the first tap
shows the tooltip (see Phones and touch screens).

## Range rings

**Range rings** in Options sets the distance between the five rings around the
receiver: every 10, 25, 50 or 100 (the default) nm (or km or miles, with that
distance unit), or off. The choice is kept in the browser.

## Dark map

The map is dark by default; **Dark map** in Options turns it light again.
**Dark map** turns the map and the panels dark. Every map colour
keeps its hue and saturation and has its lightness inverted, so water stays blue
and roads and borders keep their colours; aircraft, altitude colours and FIS-B
weather keep their own colours. The choice is kept in the browser. Settings
saved before dark became the default (without `v=2` in the saved line) do not
keep the old light default.

## Trail history

When the page opens, the plotter reads `chunks/chunks.json` and the chunks
tar1090 already writes for its own history (`INTERVAL`, `HISTORY_SIZE` and
`CHUNK_SIZE` in `/etc/default/tar1090`), oldest first, and puts the positions of
aircraft being received now in front of their trails. So the trails start up
to the chosen time back, not when the page opened. Points are thinned as they
arrive: one is kept when the aircraft turns 4 degrees, changes altitude by 250
ft, or every 20 seconds, up to 512 points per aircraft, and the drawn trail
always ends at the aircraft. The history only reaches as far back as the chunks
tar1090 lists (on a server with `INTERVAL=5` and `CHUNK_SIZE=20`, 65 chunks of
about 100 seconds, so a little under two hours), and starts again when the
tar1090 service restarts, which installing tar1090 does. Nothing has to be
installed for this.

## Flight routes

Routes come from the same service the classic map uses, `routeApiUrl` in
`config.js` (by default `https://adsb.im/api/0/routeset`; `http://` is used when
the page itself is on `http://`, as the classic map does). Lookups are off by
default; `PlotterRouteLookup = true` in `config.js` turns them on by default
(the classic map's `useRouteAPI` does not), and Options can turn them on or off
per browser. Callsigns of aircraft with positions are sent with their positions, at
most 100 in one request and one request every 30 seconds, as the service asks.
Answers are kept for 6 hours (30 minutes when the route is unknown) and shown
as ICAO codes, for example `KOKC - KDFW`. Set `routeApiUrl = ""` in `config.js`
to disable lookups for everyone. The service decides whether to answer; when it
refuses, the Route column stays empty and nothing else changes.

With FAA SWIM set up in wasm1090-extras (extras/README.md), the origin and
destination in the FAA's flight plan are shown first, and the route API is
only the fallback, in the list, labels and tooltips. The Airports board
shows the FAA's routes only. A flight the FAA has given a new destination while in the
air is ringed in orange, marked "diverting" and shown as, for example,
`KBNA - KTUL (diverted from KOKC)`.

## Serving it at /wasm1090/

The page is part of a tar1090 instance, so it is served where the instance is
(`/tar1090/`). To give it its own address, on a lighttpd server run

```
sudo bash wasm/wasm1090-lighttpd.sh
```

from this repository. It writes `/etc/lighttpd/conf-available/89-wasm1090.conf`
from the instance's `88-tar1090.conf` with every URL moved to `/wasm1090/`
(the files served stay the same), adds a redirect from the old page address
(`/tar1090/`, `/tar1090/index.html`, keeping `?lat=&lon=&zoom=`) to
`/wasm1090/`, enables it and restarts lighttpd. The classic map, `data/` and
`chunks/` still answer at `/tar1090/` too, so other tools reading them keep
working. Arguments: `wasm1090-lighttpd.sh [instance] [path]`. Run it again after
reinstalling tar1090. To undo:

```
sudo lighty-disable-mod wasm1090
sudo rm /etc/lighttpd/conf-available/89-wasm1090.conf
sudo systemctl restart lighttpd
```

The OpenStreetMap proxy rule matches any `/osm/z/x/y.pbf`, so it needs no change.
With nginx, copy the instance's `location /tar1090/ ...` blocks to
`/wasm1090/` with the same `alias` paths and add
`location = /tar1090/ { return 301 /wasm1090/$is_args$args; }`.

## OpenStreetMap detail

From zoom 6 the plotter draws OpenStreetMap vector tiles (Mapbox Vector Tile
format, OpenMapTiles schema, zoom 0-14, overzoomed beyond) over the Natural
Earth map. It requests `osm/{z}/{x}/{y}.pbf` relative to the page; the
config line `osm=osm` in `index.html` sets that path (an empty value turns
the detail off). On the server those requests go to a small caching proxy that
downloads each tile once from OpenFreeMap and keeps it on disk: install it
with the steps in [osm-cache/README.md](../osm-cache/README.md). Without it the
tile requests fail and the plotter keeps showing the Natural Earth map.

In the module, `osm.h` decodes each tile once into compact arrays (16-bit
coordinates, class codes, names folded to the font's ASCII; names in other
scripts use OpenMapTiles' `name:latin` transliteration), keeps up to 192
tiles or 80 MB in an LRU cache, requests at most 6 tiles at a time nearest the
centre first, and covers a tile that has not arrived with a loaded ancestor.
Every tile is drawn clipped to its own square so roads line up across tile
edges.

## Building the plotter

The generated inputs are committed, so `wasm/build.sh` only needs clang.
To regenerate them:

```sh
node wasm/pack-icons.js                       # html/markers.js -> plotter/icons_data.h
python wasm/pack-font.py DejaVuSans.ttf DejaVuSans-Bold.ttf   # Pillow -> plotter/font_data.h
node wasm/pack-basemap.js <natural-earth-geojson-dir>          # -> html/basemap.bin
node wasm/pack-aero.js [cache-dir]                              # -> html/aero.bin, html/obstacles.bin (downloads, Node 18+)
node wasm/pack-appicon.js                                       # -> html/images/wasm1090-192.png, -512.png
```

`pack-aero.js` downloads class B, C and D airspace from the FAA's Class_Airspace
service, `runways.csv` and `airports.csv` from https://ourairports.com/data/
and the FAA Digital Obstacle File (https://aeronav.faa.gov/Obst_Data/DAILY_DOF_DAT.ZIP,
about 16 MB), and keeps the downloads in `wasm/aero-cache/` (or the folder
given) so a rerun is offline; delete that folder to fetch fresh data.

`pack-basemap.js` reads these files from
https://github.com/nvkelso/natural-earth-vector/tree/master/geojson (public
domain): `ne_110m_land`, `ne_50m_land`, `ne_50m_lakes`,
`ne_50m_admin_0_boundary_lines_land`, `ne_50m_admin_1_states_provinces_lines`,
`ne_10m_populated_places_simple`, `ne_10m_airports`, plus
`html/geojson/US_ARTCC_boundaries.geojson`.

## Testing the plotter

```sh
node tests/test_plotter.js                                   # synthetic data, no network
node tests/test_fisb_wasm.js                                 # FIS-B decoder against fisb.js, layers, dark map, weather tied to aircraft
node tests/test_plotter_extras.js                            # outline, statistics, alerts, Find, filters, units, URL, replay, runways, touch, phone
node tests/test_plotter_insights.js                          # arrivals board, bands, obstacles, Seen today, comparison, profile, grouping
node tests/test_flightlog.js                                 # the flight log page: periods, links, rows
python3 tests/test_flightlog.py                              # the flight log database and its searches
node tests/test_board.js                                     # the airport board page: reading the ATIS
node tests/test_board_replay.js                              # the board's replay: the log at a time, positions from history chunks
python3 tests/test_extras.py                                 # the extras service: range, seen, compare, alerts
node tests/render_plotter.js out.png https://host/tar1090/   # live render to a PNG
```

`render_plotter.js` also takes `PLOTTER_VIEW="lat,lon,zoom"` to start
somewhere, `PLOTTER_FISB=events.jsonl` to replay captured `/fisb/events` lines
(one JSON object per line), and a `bench` action that times panning and full redraws.

Rendering cost at 1920x1080 (Node, one core): about 1 ms for an aircraft-only
frame. While the map is dragged, the finished image is moved by whole pixels
and only the uncovered strips are drawn, 7-10 ms a frame. A full redraw
(after a drag, on zoom, or when tiles arrive) takes about 30 ms with the
Natural Earth map and 75-115 ms at street level in dense cities. Edges add
signed coverage to an accumulation buffer, edges outside the area being drawn
are cut away, and a per-row bitset of touched cells lets the resolve skip
untouched runs, so line layers cost their length rather than the screen.

At 3840x2160 (DPR 2) zoomed out over the receiver with about 85 aircraft: about
41 ms a panning frame and 165 ms a full redraw with terrain shading (127 ms
without), against 50 and 137 ms before grouping and label thinning.

Known limits: the Natural Earth map is drawn once, so a view that crosses the
antimeridian shows ocean on one side; labels are not drawn on the strips
uncovered during a drag (they return when it ends); airspace covers the US only.
