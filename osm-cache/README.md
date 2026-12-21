# OpenStreetMap tile cache

The WebAssembly plotter (`html/index.html`, `wasm/plotter/`) draws streets,
rivers, land use, runways and place names from OpenStreetMap vector tiles. It
requests them from its own server as `osm/{z}/{x}/{y}.pbf`; `tile-cache.py`
answers those requests from a disk cache and downloads missing tiles from
[OpenFreeMap](https://openfreemap.org) (OpenMapTiles schema, zoom 0–14, no API
key). Each tile is fetched from OpenFreeMap at most once a month, and the cache
is trimmed to `OSM_CACHE_MAX_GB` (20 GB by default), oldest first.

Without this service the plotter still works with its Natural Earth base map.

It needs only `python3` (standard library). Run the commands from this folder
of the repository.

## Install (lighttpd)

wasm1090's `install.sh` installs and updates this for you (the steps below,
with the size limit set from the free disk space); `OSM_CACHE=no` skips it.
By hand:

```sh
sudo mkdir -p /usr/local/share/tar1090/osm-cache
sudo cp tile-cache.py /usr/local/share/tar1090/osm-cache/
sudo cp tar1090-osm-cache.service /etc/systemd/system/
sudo systemctl daemon-reload && sudo systemctl enable --now tar1090-osm-cache
sudo cp 88-tar1090-osm.conf /etc/lighttpd/conf-available/
sudo lighty-enable-mod tar1090-osm   # or symlink it into conf-enabled
sudo systemctl restart lighttpd
```

Check it: `curl -sI http://localhost/tar1090/osm/0/0/0.pbf` should answer
`200` with `Content-Encoding: gzip`, and `journalctl -u tar1090-osm-cache`
shows the tile URL template it resolved.

If another enabled config already loads `mod_proxy` and lighttpd refuses to
load it twice, remove the `server.modules` line from `88-tar1090-osm.conf`.

## Terrain shading

The same service answers `osm/relief/{z}/{x}/{y}.bin` (zoom 3 to 12) for the
plotter's Terrain relief layer. It downloads the Terrarium elevation tile for
that place from the Mapzen terrain tiles on AWS open data
(https://registry.opendata.aws/terrain-tiles/), shades it (light from the
north-west, at 45 degrees, steeper when zoomed out) and stores 256 x 256 bytes,
gzipped, under `relief/` in the cache directory for a year. A new tile takes
about half a second to make; after that it is read from disk. The
`88-tar1090-osm.conf` rule covers both kinds of tile. Check it:
`curl -so /dev/null -w '%{http_code}\n' http://localhost/tar1090/osm/relief/8/58/101.bin`
should print `200`.

## Settings

Environment lines in `tar1090-osm-cache.service`:

| Variable | Default | Meaning |
| --- | --- | --- |
| `OSM_CACHE_DIR` | `/var/cache/tar1090-osm` | where tiles are stored |
| `OSM_CACHE_MAX_GB` | `20` | size limit, oldest tiles removed first (checked hourly) |
| `OSM_LISTEN` | `127.0.0.1:30980` | address for lighttpd or nginx to proxy to |
| `OSM_TILEJSON` | `https://tiles.openfreemap.org/planet` | TileJSON naming the current tile URLs (re-read every 6 hours) |
| `RELIEF_URL` | `https://s3.amazonaws.com/elevation-tiles-prod/terrarium/{z}/{x}/{y}.png` | elevation tiles (Terrarium PNG encoding) for terrain shading |

After changing them: `sudo systemctl daemon-reload && sudo systemctl restart tar1090-osm-cache`.

To update the script later, copy `tile-cache.py` over the installed one and
restart the service. To remove everything:

```sh
sudo systemctl disable --now tar1090-osm-cache
sudo rm /etc/systemd/system/tar1090-osm-cache.service /etc/lighttpd/conf-enabled/88-tar1090-osm.conf
sudo rm -r /usr/local/share/tar1090/osm-cache /var/cache/tar1090-osm
sudo systemctl restart lighttpd
```

## nginx

```nginx
location ~ /osm/([0-9]+|relief/[0-9]+)/[0-9]+/[0-9]+\.(pbf|bin)$ {
    proxy_pass http://127.0.0.1:30980;
}
```

Map data © OpenStreetMap contributors, tiles © OpenMapTiles, hosted by OpenFreeMap.
Terrain: Mapzen terrain tiles (SRTM, GMTED, NED, ETOPO1 and others), AWS open data.
