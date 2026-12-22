# wasm1090-extras

An optional service for the WebAssembly plotter (`/wasm1090/`). It reads
readsb's `aircraft.json` every second and writes small files that the page
fetches as `extras/<file>`:

| File | What the page does with it |
| --- | --- |
| `range.json` | **Range by altitude band** covers the last seven days instead of the page's last hour |
| `seen.json` | **Seen today** counts the whole day, and "rare type" and "first time seen" marks become possible |
| `compare.json` | **Aircraft only the aggregator sees**, and an aggregator line in the statistics panel (only when the comparison is turned on) |
| `flights.json` | **FAA SWIM**: routes from the FAA's flight plans, arrivals and departures the FAA reported, the ATIS and departure clearances on the Airports board (only when SWIM is set up) |
| `tracks.json` | **FAA SWIM**: approach control radar tracks (STDDS TAIS) and TFMS position reports near the receiver, every 3 s; the map draws the aircraft not heard here (only when SWIM is set up) |
| `surface.json` | **FAA SWIM**: the aircraft the FAA's surface radar sees at airports near the receiver, every 3 s (only with an STDDS subscription that includes SMES) |
| `metering.json` | **FAA SWIM**: TBFM metering for flights to and from airports near the receiver (meter fix, runway, ETA and STA, delay) and those airports' metering rates, every 30 s (with a TBFM subscription) |
| `nas.json` | **FAA SWIM**: TFDM airport and flight data, traffic flow restrictions, advisories, reroutes and programs, en route and approach control status, every 30 s; the sections are described in `nas.py` |
| `faa.json` | **FAA airport delays and TFRs**: ground stops, ground delay programs and delays on the board and as map badges; temporary flight restrictions drawn on the map (public FAA data, no account) |
| `routes/<xx>.json` | **Filed route and next fixes**: the FAA's filed route and the fixes ahead with estimated times, in the aircraft's details, and the route drawn on the map for the selected aircraft (only when SWIM is set up) |
| `history/<xx>.json` | **Seen here**: each aircraft's flights at this receiver over the last 30 days, in its details panel |
| `log?<search>` | **Flight log** (`log.html`): searches of the database of flights and movements, answered by the service itself (below) |

It can also send **alerts** for emergency squawks (7500, 7600, 7700), a watch
list, go-arounds and FAA diversions to ntfy, a Discord or Slack webhook, or
email. An emergency alert also names the three nearest airports the aircraft
could use (a runway of 5,000 ft or longer for large aircraft, 3,000 ft for
others) and, with FAA SWIM, its filed route: "RCH123 squawking 7700
(emergency), C17, 30,000 ft, 60 nm from the receiver at 0°. Nearest: KTIK
12 nm at 210° (11,600 ft); ... Filed with the FAA: KDOV - KTIK".

Without the service the page still works: those features fall back to what the
page has seen itself, and the requests for these files get a 404.

It runs in a Python of its own, `/opt/wasm1090-extras-venv`, which `install.sh`
makes; the only package added is the Solace client the FAA SWIM feeds need. It
runs as a systemd service with a dynamic user and takes about 100 MB of memory
(about 150 MB with SWIM).

## Install

On the web server, from a checkout of this repository:

```sh
sudo bash extras/install.sh
```

That copies `wasm1090-extras.py` to `/usr/local/share/tar1090/extras/`,
installs and starts `wasm1090-extras.service`, writes the settings file
`/etc/default/wasm1090-extras` (only if it is not there yet), and enables the
lighttpd alias `87-wasm1090-extras.conf`, which maps `/wasm1090/extras/`,
`/tar1090/extras/` and `/extras/` (for a map at the site root, the `webroot`
instance) to `/run/wasm1090-extras/`. The alias file sorts before
`88-tar1090.conf`, `89-wasm1090.conf` and `99-tar1090-webroot.conf` so it is
matched first.

This service used to be called **tar1090x-extras**. If that is installed,
`install.sh` moves it over once: `/etc/default/tar1090x-extras` becomes
`/etc/default/wasm1090-extras` (SWIM, alerts and the rest kept), the saved
state moves to `/var/lib/wasm1090-extras`, and the old service, lighttpd alias
and `/opt/tar1090x-extras-venv` are removed. A reinstall restarts nothing else.

Check it:

```sh
systemctl status wasm1090-extras
curl -s http://localhost/wasm1090/extras/seen.json | head -c 300
```

For nginx, instead of the lighttpd file:

```nginx
location /wasm1090/extras/ {
    alias /run/wasm1090-extras/;
    add_header Cache-Control no-cache;
}
```

(use `location /extras/` for a map at the site root)

## Settings

All in `/etc/default/wasm1090-extras`; after a change run
`sudo systemctl restart wasm1090-extras`. The file is readable by root only,
because it can hold an SMTP password.

| Setting | Default | Meaning |
| --- | --- | --- |
| `EXTRAS_AIRCRAFT` | `/run/readsb/aircraft.json` | readsb's aircraft file |
| `EXTRAS_RECEIVER` | `/run/readsb/receiver.json` | the receiver position (for range and the comparison) |
| `EXTRAS_HTML` | `/usr/local/share/tar1090/html` (`html-webroot` when only that exists) | where the newest `db-*` aircraft database folder is found |
| `EXTRAS_RANGE_DAYS` | `7` | days of range history |
| `ALERT_EMERGENCY` | `1` | alert on squawks 7500, 7600, 7700 and readsb's emergency field |
| `ALERT_DIVERT` | `1` | alert when the FAA gives a flight in the air a new destination (needs FAA SWIM) |
| `ALERT_GOAROUND` | `1` | alert when an aircraft goes around at an airport near the receiver |
| `ALERT_SPECIAL` | `military,interesting,rare,new type,loitering` | Seen today reasons that also send an alert, once a day for each aircraft; empty for none |
| `ALERT_TYPES` | | aircraft types (ICAO codes such as `B52,U2,C5M`) that always send an alert |
| `FAA_STATUS` | `1` | fetch FAA airport delays (nasstatus.faa.gov) every 5 minutes; `0` off |
| `FAA_TFR` | `1` | fetch FAA TFRs (tfr.faa.gov) every 15 minutes; `0` off |
| `HISTORY_DAYS` | `30` | days of each aircraft's flights kept for "Seen here"; `0` off |
| `LOG_DAYS` | `365` | days kept in the flight log; `0` off |
| `LOG_BACKUPS` | `7` | nightly copies of the flight log kept |
| `LOG_PORT` | `30981` | the port on 127.0.0.1 that answers its searches; the web server's config names it too |
| `ALERT_WATCH` | empty | registrations, callsigns or hex codes, comma separated |
| `ALERT_NTFY` | empty | an ntfy topic URL, e.g. `https://ntfy.sh/<a-long-random-name>` |
| `ALERT_WEBHOOK` | empty | a Discord or Slack incoming webhook URL |
| `ALERT_EMAIL_TO`, `SMTP_HOST`, `SMTP_PORT`, `SMTP_USER`, `SMTP_PASS`, `SMTP_FROM`, `SMTP_TLS` | empty, `587`, `starttls` | email; `SMTP_TLS` is `starttls`, `ssl` or `none` |
| `ALERT_COOLDOWN_MIN` | `30` | minutes before the same aircraft alerts again |
| `ALERT_LINK` | empty | the map's address, so a message links to the aircraft (`?icao=<hex>` is added) |
| `COMPARE_URL` | empty (off) | an aggregator's "aircraft around a point" API, see below |
| `COMPARE_NAME` | `Aggregator` | its name on the page |
| `COMPARE_RADIUS_NM` | `100` | how far around the receiver to compare |
| `COMPARE_INTERVAL_S` | `15` | seconds between requests (at least 10) |

### Flight log

The service keeps every flight it hears in `flightlog.db` (SQLite): callsign,
aircraft, route, times, altitudes, top speed, nearest distance and what was
notable about it. With FAA SWIM it also keeps every arrival and departure the
FAA reports at airports within about 330 nm, with the runway. Go-arounds are
kept as well. The page `log.html` searches it by callsign or airline, type,
registration, airport, runway and dates, and counts what it finds by day,
airline, type, airport and runway. "What used 17C yesterday" is
`log.html?view=moves&ap=KDFW&rwy=17C&when=yesterday`.

It also keeps what the airport boards showed besides: each airport's ATIS,
runway configuration, runway visual range and FAA delays, a row for each change.
**Replay** on `board.html` shows an airport at any time from these.

The first start takes over the flights already in `history/`. A new minute of
flights is written each minute.

**Anyone who can open the map can search the log.** It holds what the map
showed at the time; to keep it off a public site, set `LOG_DAYS=0`, or put
`log.html` and `extras/log` behind the web server's own login.

Searches go to `127.0.0.1:30981`, passed on by lighttpd's `mod_proxy`
(`install.sh` sets that up). They only read, two run at a time, and each is
stopped after six seconds. For nginx, add this before the `extras/` location:

```nginx
location = /wasm1090/extras/log {
    proxy_pass http://127.0.0.1:30981;
}
```

#### Backups

`wasm1090-flightlog-backup.timer` copies the log each night (09:15 UTC) to
`/var/backups/wasm1090-extras/`, checked and compressed, and keeps the newest
seven. They are on the same disk as the log: to survive the loss of the server,
copy that folder elsewhere too. To make one now:
`sudo systemctl start wasm1090-flightlog-backup`. To restore one:

```sh
sudo systemctl stop wasm1090-extras
sudo sh -c 'cd /var/lib/private/wasm1090-extras &&
  mkdir -p /root/flightlog-old && mv flightlog.db* /root/flightlog-old/ &&
  zcat /var/backups/wasm1090-extras/flightlog-<date>.db.gz > flightlog.db &&
  chown --reference=. flightlog.db'
sudo systemctl start wasm1090-extras
```

### Alerts

Nothing is sent until at least one of `ALERT_NTFY`, `ALERT_WEBHOOK` or
`ALERT_EMAIL_TO` with `SMTP_HOST` is set. A message reads like
"RCH123 squawking 7700 (emergency), C17, 30,000 ft, 60 nm from the receiver at 0°".
To try the settings:

```sh
sudo bash -c 'set -a; . /etc/default/wasm1090-extras; python3 /usr/local/share/tar1090/extras/wasm1090-extras.py --test-alert'
```

The page's own alerts (browser notifications, Options > Alerts) are separate
and only work while the page is open; these come from the server at any time.

### Aggregator comparison

Off by default, because it sends the receiver's position to a third party
every `COMPARE_INTERVAL_S` seconds. Set `COMPARE_URL` to a readsb-style API
that returns `{"ac": [...]}`, with `{lat}`, `{lon}` and `{nm}` filled in:

| Aggregator | `COMPARE_URL` |
| --- | --- |
| adsb.fi | `https://opendata.adsb.fi/api/v2/lat/{lat}/lon/{lon}/dist/{nm}` |
| airplanes.live | `https://api.airplanes.live/v2/point/{lat}/{lon}/{nm}` |
| adsb.lol | `https://api.adsb.lol/v2/point/{lat}/{lon}/{nm}` |

Read the service's terms first; these allow light personal use (about one
request a second at most). `compare.json` then lists the aircraft the
aggregator has within the radius that this receiver has had no position for in
the last minute, and the counts of both.

### FAA SWIM

With the FAA's SWIM Cloud Distribution Service (SCDS), the FAA becomes the
authority for routes and for arrivals and departures:

- **Routes.** The origin and destination in the FAA's flight plan (SFDPS) are
  shown ahead of the route API's guess, for flights departing from, arriving
  at or flying within about 330 nm of the receiver.
- **Diversions.** When the FAA gives a flight in the air a new destination
  airport, the page rings it in orange on the map, adds "diverting" to its
  interesting marks and shows "(diverted from KOKC)" after its route. Going
  back to the first destination clears it. Only a change of destination with
  the same origin (and the same FAA flight id, when the FAA sends one) counts:
  the next flight under the same callsign, such as the return leg of an
  out-and-back from a hub, starts afresh. The diversion is listed under
  Seen today, and sent as an alert (`ALERT_DIVERT`) like "SWA615 diverting to
  KTUL (was KOKC), from KBNA, B737" when alerts are set up.
- **Arriving next.** Flights in the air whose flight plan ends at an airport
  are listed under it on the Airports board with the FAA's estimated arrival
  time, soonest first, until they land; cancelled flights are left out.
- **ATIS and runway visibility.** The digital ATIS (it arrives in the STDDS
  TDES feed) and runway visual range (APDS, in STDDS airport data) for
  airports near the receiver go under the airport's heading on the board;
  visual ranges are shown only when below 6,000 ft.
- **Arrivals and departures.** Landings and take-offs the FAA reports go on the
  Airports board marked **FAA**, with the FAA's time and runway: surface
  movement events (SMES, at airports with surface radar) and actual times in
  flight plans. The board still shows the ones the page works out from
  positions, and merges the two when they are the same movement.
- **Aircraft on the ground.** At airports with surface radar (ASDE-X or
  ASSC: DFW, IAH, MCI and the other big ones), SMES also sends the radar's
  tracks, about once a second each: position, speed and heading, and in
  every few reports the callsign, address, type, origin and destination.
  The service keeps those within 330 nm of the receiver, aircraft only (no
  vehicles, nothing unnamed), and writes them to `surface.json` every 3 s.
  The map draws them in teal, zoomed in, where the receiver does not hear
  the aircraft itself, and the board page lists them on the ground (gate,
  taxiing, on a runway). Receivers rarely hear aircraft on the ground more
  than a few miles away, so this is what fills in a distant airport.
- **Departing next.** Tower departure events (TDES) are the tower's departure
  clearances: the aircraft, its gate, its departure procedure (read from the
  clearance text, "CLEARED TRUPR3 DEPARTURE") and destination. A pinned
  airport lists the aircraft cleared and not yet seen taking off.
- **TFMS** (Traffic Flow Management, optional):
  - **Flight data**: the FAA's latest departure and arrival estimates
    (metered times included), actual departure and arrival times, and
    flights to and from nearby airports before they reach FDPS airspace.
    A **controlled departure time (EDCT)** from a delay program shows in red
    on the aircraft's details as `EDCT  22:07Z`.
  - **Flow data**: ground stops and ground delay programs at nearby airports
    as the FAA issues them, with average and longest delay and the number of
    flights held. They join the airport status (badges on the map, the
    board) marked `[TFMS]`, where the public status page has none. Each
    nearby airport's **runways in use, arrival/departure rates and IMC/VMC**
    lead its line on the Airports board: `Arr 17L/18R  Dep 17R/18L  rates 60/48  IMC`.
- **Aircraft not heard here** (Options > Map, each on its own checkbox):
  - **Approach radar** (STDDS TAIS): the approach controls' radar tracks,
    every few seconds, with or without ADS-B, so Mode C only aircraft
    too. Outlined in **lime green**, filled by altitude, labelled
    `TAIS D10  11,000 ft`.
  - **TFMS positions**: the FAA's position report for each flight the
    centres track near the receiver, about once a minute, moved on along
    its track between reports (the heading is worked out from the last
    report, or towards the next point the FAA has the flight reaching).
    Outlined in **cyan**. A flight the approach control also has is shown
    only as TAIS.

  Both leave out any aircraft heard here, by its address or callsign, and
  neither shows on the board page's surface map.
- **Approach control** (STDDS TAIS): the selected aircraft's details say
  `Approach D10  assigned 11,000 ft  scratchpad 17R  IFR`; aircraft the FAA's
  flight plans lack (VFR flights on flight following, say) get their origin
  and destination, and flight plans without an aircraft address get one.
- **Metering** (TBFM): for flights to and from airports within 330 nm, the
  meter fix, gate, runway and configuration TBFM assigned, the estimated and
  scheduled times at the meter fix and the runway, the delay between them and
  whether the schedule is frozen; for those airports, their arrival, runway,
  meter fix and gate rates, their configuration and which centres are
  metering to them. Written to `metering.json` every 30 s. Where several
  centres meter one flight, the one that gives it a runway (the arrival
  airport's) sets its meter fix.
- **The tower's flight data** (TFDM), at airports within 330 nm that have it:
  the airport's configuration and rates, demand in 15-minute bins, predicted
  gridlock and closed taxiways and runways; each flight's off-block, runway
  and taxi times, queue wait, runway, fix and departure delay with its cause;
  and the tower's traffic management restrictions (APREQs, miles in trail,
  programs that reach it). In `nas.json`.
- **Traffic flow management** (the rest of TFMS flow data): deicing,
  restrictions, general advisories, reroutes, flow constrained areas, program
  parameters (flights, delays, rates of ground stops and delay programs), slot
  lists, flights caught by a flow constrained area, reroute amendments, route
  availability (RAPT) and TFMS's service status. Nationwide, with what names
  an airport within 330 nm marked `near`. In `nas.json`.
- **En route status** (SFDPS): route segments opened and closed and how
  sectors are combined (AIXM), each centre's host computer status (metering
  on or off, RVSM), and the feed's own status. Approach controls' status
  (STDDS TAIS) and runway safety logic hold bars (STDDS SMES) too. In
  `nas.json`. A hold bar message is a bit mask of the airport's lit hold
  bars; which hold bar a bit is, the FAA does not send, so they are kept by
  number.
- **Only the receiver's area.** The feeds can send the whole country. A
  message is read only when one of its flights departs from or arrives at an
  airport within 330 nm, is reported within 330 nm (passing over), or is a
  flight already followed; the rest are passed over before they are parsed.
  The log says every 15 minutes how many messages each feed sent and how many
  were passed over.
- **Kept across restarts.** Flight plans, reported movements, the ATIS,
  clearances, TFMS programs and runway configurations are saved to `/var/lib/wasm1090-extras/swim.json` every
  5 minutes and when the service stops, so after a restart the board does not
  start empty.

Setting it up:

1. Register at [portal.swim.faa.gov](https://portal.swim.faa.gov) (free; the
   FAA approves accounts by hand).
2. Create subscriptions. Useful ones:
   - **SFDPS**, Flight data (FIXM), for the en-route centres (ARTCCs) around
     the receiver, for example ZFW, ZKC and ZME for Oklahoma, or all of them
     (the service keeps only what concerns the receiver's area).
   - **STDDS**, with SMES (surface movement events and the surface radar's
     tracks) for airports with surface radar, TDES (tower departure events, which also carry the
     digital ATIS) and airport data (for runway visual range) for your
     airports, and Terminal Automation Information (TAIS): each approach
     control's flight data for the aircraft it works (address, callsign,
     type, airports, assigned altitude, scratchpads, VFR or IFR). Only
     approach controls within 330 nm are read: each one's first position
     decides, and the others are passed over without being decoded.
   - **TFMS**, R14 Flight Data and R14 Flow Data (and Status): the URL is
     `tcps://ems4.swim.faa.gov:55443`, VPN `TFMS`.
   - **TFDM** (optional; Flight Data, Flight Delay, Traffic Management
     Restrictions, Airport Information): `tcps://ems3.swim.faa.gov:55443`,
     VPN `TFDM`.
   - **TBFM** (optional; Metering Publication, 4.15 format):
     `tcps://ems4.swim.faa.gov:55443`, VPN `TBFM`.
3. Each subscription's **Connection details** give a URL
   (`tcps://ems...swim.faa.gov:55443`), a message VPN, a user name, a queue and
   a password. Put them in `/etc/default/wasm1090-extras` as `SWIM_FDPS_*`,
   `SWIM_STDDS_*`, `SWIM_TFMS_*`, `SWIM_TFDM_*` and `SWIM_TBFM_*`. Put the password in yourself, without it showing on screen
   or in your shell history:

   ```sh
   sudo bash -c 'read -rsp "SFDPS password: " P; echo; sed -i "s|^SWIM_FDPS_PASSWORD=.*|SWIM_FDPS_PASSWORD=$P|" /etc/default/wasm1090-extras'
   sudo systemctl restart wasm1090-extras
   ```

   The file is readable only by root (mode 600). The service never logs the
   passwords.
4. `journalctl -u wasm1090-extras` shows `SWIM FDPS: connected`; within a
   minute `extras/flights.json` lists flights.

Messages are taken from the queues as they arrive; whatever arrives while the
service is stopped waits in the queue for a while (the FAA's limit), then is
dropped. The first few tower departure events and unfamiliar surface events are
kept in `/var/lib/wasm1090-extras/swim-samples/`, so their format can be
checked. `extras/swim-capture.py` saves examples of whatever a subscription
sends:

```sh
sudo bash -c 'set -a; . /etc/default/wasm1090-extras; /opt/wasm1090-extras-venv/bin/python /usr/local/share/tar1090/extras/swim-capture.py STDDS 180 /root/swim-samples'
```

(stop the service first, or it shares the messages with the capture).

#### Filed routes on the map

The FAA sends a flight plan's route as text (`KBNA.KRSTA4.OLSIE..IIU..KORD`)
and its fixes by name. To draw it, the service (`nasr.py`) downloads the FAA's
own fixes, navaids, airways, departure procedures (SIDs) and arrivals (STARs):
the public NASR files, about 7 MB, from
`https://nfdc.faa.gov/webContent/28DaySub/extra/` (no account), once every
28 days when a new edition takes effect. They are kept in
`/var/lib/wasm1090-extras/nasr/<edition>/`; older editions are deleted.

It places each part of the route: airports, fixes and navaids by name (where a
name is used twice, the one near the route), airways between where the flight
joins and leaves them, procedures along the named transition and the part all
runways share, navaid radial and distance points (`SSO222025`: 25 nm on the
222 degree radial of SSO) and latitude/longitude points. A part it cannot place
(a private waypoint, say) is left out and the line goes straight past it. The
points go in `routes/<xx>.json`; the page draws them only for the aircraft you
select.

### FAA airport status and TFRs

Public FAA data, fetched without an account (`FAA_STATUS`, `FAA_TFR`):

- **Airport status** (nasstatus.faa.gov, every 5 minutes): ground stops,
  ground delay programs, arrival and departure delays and closures. They go
  under the airport on the Airports board (red for a ground stop or a
  closure, amber for delays, grey for "closed to" some traffic), and as a
  red or amber badge by the airport on the map, with the details on hover.
- **Temporary flight restrictions** (tfr.faa.gov, every 15 minutes): the
  shapes, and for TFRs within 600 nm of the receiver their altitudes, times
  and NOTAM text (fetched again only when a TFR changes). TFRs in force are
  drawn in red, those starting within 24 hours dashed in orange; hovering
  shows the details. An aircraft inside one in force and within its
  altitudes gets a red ring, and one heading into it within 2 minutes a
  dashed red ring. A ceiling given above the ground is taken from the
  elevation of the nearest airport. Options > Map > "FAA TFRs and airport
  delays" turns both off on the page.

Both fetch the FAA's national lists with the User-Agent `wasm1090-extras/1.0`;
nothing about the receiver is sent.

### Notable aircraft

Seen today lists aircraft that are military, noted in the aircraft database
(government and others), a **rare** type (seen on two days or fewer in the last
30), a **new type** (never seen here before; from the third day the service
runs) or **loitering**. With alerts set up, each of these reasons named in
`ALERT_SPECIAL` sends one alert a day for each aircraft, like "RCH123
(military) in range, C17 05-1234, 30,000 ft, 60 nm from the receiver at 0°";
`ALERT_TYPES` adds types that always send one. Military aircraft are common
near military airfields: take `military` out of `ALERT_SPECIAL` if they are too
many.

**Loitering** (survey, photo or patrol flights): for 30 minutes or more an
aircraft stayed within 10 nm of one point, flew at least 30 nm doing it, kept
within 1,500 ft of one altitude (flight training throws its altitude about),
and the middle of the area is not within 3 nm of a runway of 2,000 ft or more
(pattern work). The page rings it in green and its details say for how long.

### Go-arounds

From the positions the receiver hears (`approach.py`, and the same rules in
the page): an aircraft on final for a runway of 4,000 ft or longer near the
receiver (lined up within 20 degrees and 0.8 nm, 0.3 to 6 nm out, under
1,500 ft above the airport) that climbs 500 ft above the lowest it got, at
over 300 ft/min, within 5 minutes and without touching down, having been
below 1,000 ft. Light aircraft (ADS-B category A1, or a piston type in the
aircraft database when there is no category), gliders and helicopters are
left out: their practice approaches and touch-and-goes at training airports
are not go-arounds. It is listed under Seen today and sent as an alert
(`ALERT_GOAROUND`) like "SWA1 went around at KOKC runway 17R, B738". The
page shows it on the Airports board as **G/A** and rings the aircraft in
magenta for 10 minutes.

### Flight history

Each aircraft's flights at this receiver: a flight is a stretch of reception
with gaps under 20 minutes and one callsign, with the FAA flight plan's
origin and destination when FAA SWIM is set up. Kept for `HISTORY_DAYS`
(30) days in `/var/lib/wasm1090-extras/history/<day>.json`, and written for
the page every 10 minutes as `history/<first two hex characters>.json`. The
page shows "Seen here: 12 flights in 30 days" and the latest few in the
selected aircraft's details.

## What counts as interesting

From the aircraft database tar1090 serves: military, flagged as interesting,
or a PIA (privacy) address; helicopters (from the type's description). From
the aircraft's state: 50,000 ft or higher, or 650 kt or faster. From this
service's history: a type seen here on at most two other occasions in the last
30 days (once there are three days of history), and an address never seen
here before (once the service has run for two days). Each aircraft is listed
once per reason per day.

## Files it keeps

`/var/lib/wasm1090-extras/state.json` (the range history, the day's aircraft,
30 days of type counts), `known.txt` (every address seen), `swim.json` (FAA
SWIM data, when set up), `nasr/` (the FAA's fixes, airways and procedures, with
SWIM) and `history/` (each day's flights), saved every
5 minutes and when the service stops, and `flightlog.db` (the flight log),
written every minute. `/run/wasm1090-extras/` holds the output
files.

## Remove

```sh
sudo systemctl disable --now wasm1090-extras
sudo rm /etc/systemd/system/wasm1090-extras.service /etc/lighttpd/conf-enabled/87-wasm1090-extras.conf /etc/lighttpd/conf-available/87-wasm1090-extras.conf
sudo rm -f /etc/lighttpd/conf-enabled/86-wasm1090-extras-proxy.conf
sudo rm -r /usr/local/share/tar1090/extras /var/lib/wasm1090-extras /var/lib/private/wasm1090-extras /opt/wasm1090-extras-venv /etc/default/wasm1090-extras
sudo systemctl restart lighttpd
```

## Test

```sh
python3 tests/test_extras.py
python3 tests/test_flightlog.py
python3 tests/test_nasr.py
python3 tests/test_swim.py
python3 tests/test_faa.py
```

It runs the service once against made-up readsb files and a small aircraft
database, with a local stand-in for an aggregator and for ntfy.
`test_swim.py` runs the SWIM parsers on FAA messages in `tests/swim/`; it
needs neither an FAA account nor the Solace client.
