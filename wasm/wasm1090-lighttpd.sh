#!/bin/bash
# Serve a tar1090 instance's pages at /wasm1090/ as well (lighttpd), and send
# the old address of the WebAssembly map there. The classic map, data/ and
# chunks/ keep working at /tar1090/ too, so nothing else that reads them breaks.
#
# usage: sudo bash wasm/wasm1090-lighttpd.sh [instance] [path]
#   instance  the tar1090 instance name (default tar1090: /tar1090/)
#   path      the new address (default wasm1090: /wasm1090/)
#
# The new config is made from 88-<instance>.conf, which tar1090's install.sh
# writes; run this again after reinstalling tar1090 so the two stay the same.
# Undo: sudo lighty-disable-mod wasm1090; rm /etc/lighttpd/conf-available/89-wasm1090.conf
set -e
instance="${1:-tar1090}"
name="${2:-wasm1090}"
case "$instance$name" in *[!A-Za-z0-9_-]*) echo "instance and path: letters, digits, - and _ only" >&2; exit 1 ;; esac
avail=/etc/lighttpd/conf-available
src="$avail/88-$instance.conf"
dst="$avail/89-$name.conf"
[ -f "$src" ] || { echo "$src is missing: install tar1090 first" >&2; exit 1; }

{
    echo "# /$name/: made by tar1090x wasm/wasm1090-lighttpd.sh from 88-$instance.conf"
    echo "# (run the script again after reinstalling tar1090)"
    echo
    # only the URLs, which are the strings starting "/<instance> or "^/<instance>; file paths stay
    sed -e "s#\"/$instance/#\"/$name/#g" -e "s#\"^/$instance#\"^/$name#g" "$src"
    echo
    echo "# the pages (the map also as the bare /$name/) are always checked for a new version:"
    echo "# they name the hashed plotter_*.wasm, so a stale copy keeps an old build running"
    printf '$HTTP["url"] =~ "^/%s/((index|board|log)\\.html)?$" {\n    setenv.set-response-header = ( "Cache-Control" => "no-cache, must-revalidate" )\n}\n' "$name"
    echo
    echo "# the old address of the map goes to the new one"
    printf 'url.redirect += (\n  "^/%s/(index\\.html)?(\\?.*)?$" => "/%s/$2"\n)\n' "$instance" "$name"
} > "$dst.new"
mv "$dst.new" "$dst"

if command -v lighty-enable-mod >/dev/null; then
    lighty-enable-mod "$name" >/dev/null || true
else
    ln -sf "../conf-available/89-$name.conf" "/etc/lighttpd/conf-enabled/89-$name.conf"
fi
lighttpd -tt -f /etc/lighttpd/lighttpd.conf
systemctl restart lighttpd
echo "/$name/ is served; /$instance/ redirects there"
