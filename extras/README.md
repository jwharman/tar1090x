# tar1090x-extras

An optional service for the WebAssembly plotter (`/wasm1090/`). It reads
readsb's `aircraft.json` every second and writes three small files that the
page fetches as `extras/<file>`:

| File | What the page does with it |
| --- | --- |
| `range.json` | **Range by altitude band** covers the last seven days instead of the page's last hour |
| `seen.json` | **Seen today** counts the whole day, and "rare type" and "first time seen" marks become possible |
| `compare.json` | **Aircraft only the aggregator sees**, and an aggregator line in the statistics panel (only when the comparison is turned on) |

It can also send **alerts** for emergency squawks (7500, 7600, 7700) and for a
watch list to ntfy, a Discord or Slack webhook, or email.

Without the service the page still works: those features fall back to what the
page has seen itself, and the requests for these files get a 404.

Only the Python 3 standard library is used. It runs as a systemd service with a
dynamic user and takes about 100 MB of memory.

## Install

On the web server, from a checkout of this repository:

```sh
sudo bash extras/install.sh
```

That copies `tar1090x-extras.py` to `/usr/local/share/tar1090/extras/`,
installs and starts `tar1090x-extras.service`, writes the settings file
`/etc/default/tar1090x-extras` (only if it is not there yet), and enables the
lighttpd alias `87-tar1090x-extras.conf`, which maps `/wasm1090/extras/` and
`/tar1090/extras/` to `/run/tar1090x-extras/`. The alias file sorts before
`88-tar1090.conf` and `89-wasm1090.conf` so it is matched first.

Check it:

```sh
systemctl status tar1090x-extras
curl -s http://localhost/wasm1090/extras/seen.json | head -c 300
```

For nginx, instead of the lighttpd file:

```nginx
location /wasm1090/extras/ {
    alias /run/tar1090x-extras/;
    add_header Cache-Control no-cache;
}
```

## Settings

All in `/etc/default/tar1090x-extras`; after a change run
`sudo systemctl restart tar1090x-extras`. The file is readable by root only,
because it can hold an SMTP password.

| Setting | Default | Meaning |
| --- | --- | --- |
| `EXTRAS_AIRCRAFT` | `/run/readsb/aircraft.json` | readsb's aircraft file |
| `EXTRAS_RECEIVER` | `/run/readsb/receiver.json` | the receiver position (for range and the comparison) |
| `EXTRAS_HTML` | `/usr/local/share/tar1090/html` | where the newest `db-*` aircraft database folder is found |
| `EXTRAS_RANGE_DAYS` | `7` | days of range history |
| `ALERT_EMERGENCY` | `1` | alert on squawks 7500, 7600, 7700 and readsb's emergency field |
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

### Alerts

Nothing is sent until at least one of `ALERT_NTFY`, `ALERT_WEBHOOK` or
`ALERT_EMAIL_TO` with `SMTP_HOST` is set. A message reads like
"RCH123 squawking 7700 (emergency), C17, 30,000 ft, 60 nm from the receiver at 0°".
To try the settings:

```sh
sudo bash -c 'set -a; . /etc/default/tar1090x-extras; python3 /usr/local/share/tar1090/extras/tar1090x-extras.py --test-alert'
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

## What counts as interesting

From the aircraft database tar1090 serves: military, flagged as interesting,
or a PIA (privacy) address; helicopters (from the type's description). From
the aircraft's state: 50,000 ft or higher, or 650 kt or faster. From this
service's history: a type seen here on at most two other occasions in the last
30 days (once there are three days of history), and an address never seen
here before (once the service has run for two days). Each aircraft is listed
once per reason per day.

## Files it keeps

`/var/lib/tar1090x-extras/state.json` (the range history, the day's aircraft,
30 days of type counts) and `known.txt` (every address seen), saved every
5 minutes and when the service stops. `/run/tar1090x-extras/` holds the output
files.

## Remove

```sh
sudo systemctl disable --now tar1090x-extras
sudo rm /etc/systemd/system/tar1090x-extras.service /etc/lighttpd/conf-enabled/87-tar1090x-extras.conf /etc/lighttpd/conf-available/87-tar1090x-extras.conf
sudo rm -r /usr/local/share/tar1090/extras /var/lib/tar1090x-extras /etc/default/tar1090x-extras
sudo systemctl restart lighttpd
```

## Test

```sh
python3 tests/test_extras.py
```

It runs the service once against made-up readsb files and a small aircraft
database, with a local stand-in for an aggregator and for ntfy.
