# wasm1090

A live ADS-B map for your own receiver, drawn entirely in WebAssembly, with
an airport board and optional FAA data.

wasm1090 is built on [tar1090](https://github.com/wiedehopf/tar1090) by
Matthias Wirth, and works with an existing
[readsb](https://github.com/wiedehopf/readsb) or dump1090-fa decoder in the same
way. Its default page is a new map: one C program
([wasm/plotter/](wasm/plotter/)) compiled to `plotter.wasm`, which draws every
pixel itself into a canvas. It has no OpenLayers, no jQuery and no map tile
server. tar1090's OpenLayers map is still there at `classic.html`.

Live example: https://planeplotter.jwharman.com/wasm1090/

## What it does

**The map**
- Natural Earth base map, with OpenStreetMap detail worldwide from zoom 6:
  streets, water, land use, buildings, runways and taxiways, and place names.
  Optional terrain shading.
- tar1090's 92 aircraft icons, coloured by altitude. Trails, trail history at
  page load, dead reckoning between updates, labels, lead lines, a dark map,
  and grouping of aircraft when zoomed out.
- The receiver's 24-hour coverage outline and its range by altitude band. US
  class B, C and D airspace, runways, ARTCC boundaries and FAA obstacles.
- Traffic replay, a statistics panel, an altitude profile for the selected
  aircraft, and shareable links that carry the view, the layers and the
  selected aircraft.

**Aircraft**
- An aircraft list, a Find box, filters, units, and everything an aircraft
  sends in its details: selected altitude and heading, autopilot modes, air
  data, wind and temperature, and the integrity and accuracy figures.
- Flight routes. With FAA SWIM: the filed route drawn on the map, and the
  next fixes with the FAA's estimated times.
- Alerts for emergency squawks, a watch list, notable or rare aircraft,
  loitering, and aircraft off their filed route. They show in the browser
  and, with the extras service, can go to ntfy, Discord, Slack or email.

**Weather (FIS-B from 978 MHz UAT)**
- METAR, TAF, PIREP, NOTAM/TFR, AIRMET and SIGMET, and NEXRAD radar with a
  time loop. These are tied to each aircraft: its destination's weather, the
  advisory areas it is in, and pilot reports near it.

**Airports**
- An Airports board with the last hour's arrivals and departures, the runways
  in use, go-arounds and the approach in progress.
- `board.html?airport=KOKC`: a page for one airport, laid out like a flight
  information display. It has departures and arrivals with their status, the
  ATIS, a runway diagram with the wind components, FAA status and metering, a
  movements timeline, final approach strips, a surface map, and a list of
  the aircraft on the ground.

**FAA data (optional, from the extras service)**
- Public FAA airport delays and TFRs, with no account needed.
- With an FAA SWIM account: flight plans and reported movements (TFMS), the
  ATIS and tower clearances (STDDS, TFDM), approach control and surface radar
  tracks (TAIS, ASDE-X, ASSC), and TBFM metering. Aircraft the FAA tracks but
  this receiver does not hear are drawn too.

The page can be installed as an app, opens offline, and has a phone layout.

## Install

wasm1090 installs as a tar1090 instance and adds pages and services next to
it. You need a Debian, Raspberry Pi OS or Ubuntu machine with readsb (or
dump1090-fa) already running, and lighttpd or nginx.

> **Do not use tar1090's one-line installer.** `install.sh` without `test`
> fetches upstream tar1090 from GitHub and would replace these pages. Always
> install from a checkout with `install.sh test`, as shown below.

```sh
git clone https://github.com/jwharman/wasm1090.git
cd wasm1090
sudo ./install.sh test                 # tar1090 with the wasm1090 pages, at /tar1090/
sudo bash wasm/wasm1090-lighttpd.sh    # also serve them at /wasm1090/ (lighttpd)
```

Then open `http://<your-pi>/wasm1090/`. Run the same commands from an updated
checkout (`git pull`) to update. A reinstall restarts tar1090, which clears
the trail history the map loads at page load, so it builds up again from
then on.

Two optional server parts add more:

| Part | Adds | Setup |
| --- | --- | --- |
| OpenStreetMap tile cache | Street-level map detail and terrain shading. Without it, the map uses its built-in Natural Earth base map. | [osm-cache/README.md](osm-cache/README.md) |
| tar1090x-extras | Seven days of range by altitude, the day's counts and rare types, flight history, alerts to ntfy, Discord, Slack or email, aggregator comparison, FAA delays and TFRs, and FAA SWIM | [extras/README.md](extras/README.md) (`sudo bash extras/install.sh`) |

## Documentation

| File | Covers |
| --- | --- |
| [wasm/README.md](wasm/README.md) | The map and the board page: every feature, the keys, URL parameters, and how the module and its loader work |
| [extras/README.md](extras/README.md) | The extras service: its files, settings, alerts and FAA SWIM setup |
| [osm-cache/README.md](osm-cache/README.md) | The OpenStreetMap and terrain tile cache |
| [FISB.md](FISB.md) | FIS-B weather from a 978 MHz UAT receiver |
| [README-tar1090.md](README-tar1090.md) | tar1090's own README: configuration, multiple instances, the classic map, and uninstalling |
| [README-query.md](README-query.md) | tar1090's URL query parameters for the classic map |

## Development

```sh
wasm/build.sh                 # builds html/plotter.wasm and html/tar1090.wasm (clang with the wasm32 target, wasm-ld)
node tests/test_plotter.js    # plus the other tests/test_*.js
python3 tests/test_swim.py    # plus the other tests/test_*.py
```

The built `.wasm` files and the packed map data (`basemap.bin`, `aero.bin`,
`obstacles.bin`, `egm96.bin`) are committed, so installing does not need a
compiler. The `wasm/pack-*.js` scripts rebuild the data files. Run
`pack-aero.js` after each 56-day FAA airspace update.
`tests/render_plotter.js` renders the map to a PNG without a browser.

## Credits and license

wasm1090 is based on tar1090 by Matthias Wirth, which is based on dump1090 by
FlightAware and others, and it keeps their license: the GNU General Public
License (see [LICENSE](LICENSE)). It has no warranty. Map data comes from
Natural Earth, OpenStreetMap (via OpenFreeMap), OurAirports and the FAA.
Terrain comes from the Mapzen terrain tiles.
