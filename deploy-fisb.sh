#!/bin/bash
# Deploy only the optional FIS-B browser assets with validation and rollback.
set -Eeuo pipefail

src=${1:-"$(cd "$(dirname "$0")" && pwd)/html"}
target=${2:-/usr/local/share/tar1090/html}
health_url=${3:-}
stamp=$(date -u +%Y%m%dT%H%M%SZ)
backup="$target/.fisb-backups/$stamp"
files=(fisb.js fisbLayers.js fisb_stations.js fisb-console.js fisb-console.css fisb-console.html wasm.js tar1090.wasm)
installed=()

fail() { echo "[ERROR] $*" >&2; exit 1; }
[[ -d "$src" ]] || fail "source directory not found: $src"
[[ -d "$target" ]] || fail "target directory not found: $target"
for file in "${files[@]}"; do [[ -s "$src/$file" ]] || fail "missing source asset: $src/$file"; done
if command -v node >/dev/null; then
    node --check "$src/fisb.js"
    node --check "$src/fisbLayers.js"
    node --check "$src/fisb-console.js"
    node --check "$src/wasm.js"
else
    echo "[WARN] node is unavailable; run repository tests before deploying" >&2
fi

mkdir -p "$backup"
rollback() {
    status=$?
    if (( status == 0 )); then return; fi
    echo "[ROLLBACK] restoring FIS-B assets from $backup" >&2
    for file in "${installed[@]}"; do
        if [[ -e "$backup/$file" ]]; then install -m 0644 "$backup/$file" "$target/$file"; else rm -f "$target/$file"; fi
    done
    exit "$status"
}
trap rollback EXIT

for file in "${files[@]}"; do
    [[ -e "$target/$file" ]] && cp -a "$target/$file" "$backup/$file"
    install -m 0644 "$src/$file" "$target/$file"
    installed+=("$file")
done

if command -v lighttpd >/dev/null && [[ -r /etc/lighttpd/lighttpd.conf ]]; then
    lighttpd -tt -f /etc/lighttpd/lighttpd.conf
fi
if [[ -n "$health_url" ]]; then
    command -v curl >/dev/null || fail "curl is required when a health URL is supplied"
    curl --fail --silent --show-error --max-time 10 "$health_url" >/dev/null
fi

trap - EXIT
echo "[OK] deployed ${#files[@]} FIS-B assets to $target"
echo "[OK] rollback snapshot: $backup"
