#!/bin/bash
# Installs wasm1090-extras: the service, its settings file and the lighttpd alias.
#   sudo bash extras/install.sh
set -e
cd "$(dirname "$0")"

# This service was called tar1090x-extras. Move such a setup over once: its settings
# (SWIM, alerts), its saved state (range, seen today, history), then drop the old
# service, alias, venv and script. Nothing happens once wasm1090-extras has settings.
if [[ -f /etc/default/tar1090x-extras && ! -f /etc/default/wasm1090-extras ]]; then
    echo "moving tar1090x-extras over to wasm1090-extras"
    systemctl disable --now tar1090x-extras 2>/dev/null || true
    mv /etc/default/tar1090x-extras /etc/default/wasm1090-extras
    chmod 0600 /etc/default/wasm1090-extras
    # DynamicUser keeps its state in /var/lib/private/<name>, with /var/lib/<name> a link to it
    for base in /var/lib/private /var/lib; do
        if [[ -d $base/tar1090x-extras && ! -L $base/tar1090x-extras && ! -e $base/wasm1090-extras ]]; then
            mv $base/tar1090x-extras $base/wasm1090-extras
        fi
    done
    rm -f /var/lib/tar1090x-extras  # the old link, if it was one
fi
rm -f /etc/systemd/system/tar1090x-extras.service /usr/local/share/tar1090/extras/tar1090x-extras.py
rm -f /etc/lighttpd/conf-enabled/87-tar1090x-extras.conf /etc/lighttpd/conf-available/87-tar1090x-extras.conf
rm -rf /opt/tar1090x-extras-venv

install -d /usr/local/share/tar1090/extras
install -m 0755 wasm1090-extras.py /usr/local/share/tar1090/extras/
install -m 0644 swim.py nas.py faa.py approach.py nasr.py flightlog.py /usr/local/share/tar1090/extras/
install -m 0755 swim-capture.py flightlog-backup.py /usr/local/share/tar1090/extras/
# a Python of its own, with the Solace client the FAA SWIM feeds need
if [[ ! -x /opt/wasm1090-extras-venv/bin/python ]]; then
    python3 -m venv /opt/wasm1090-extras-venv || { apt-get install -y python3-venv && python3 -m venv /opt/wasm1090-extras-venv; }
fi
/opt/wasm1090-extras-venv/bin/pip install --quiet --upgrade solace-pubsubplus
install -m 0644 wasm1090-extras.service wasm1090-flightlog-backup.service wasm1090-flightlog-backup.timer /etc/systemd/system/
if [[ ! -f /etc/default/wasm1090-extras ]]; then
    install -m 0600 wasm1090-extras.default /etc/default/wasm1090-extras
    echo "settings: /etc/default/wasm1090-extras (alerts and the aggregator comparison are off until set there)"
fi
if [[ -d /etc/lighttpd/conf-enabled ]]; then
    install -m 0644 87-wasm1090-extras.conf /etc/lighttpd/conf-available/
    # the flight log's searches go through mod_proxy: load it, unless another config already does
    rm -f /etc/lighttpd/conf-enabled/86-wasm1090-extras-proxy.conf
    if ! grep -qsE '^[^#]*"mod_proxy"' /etc/lighttpd/lighttpd.conf /etc/lighttpd/conf-enabled/*; then
        echo 'server.modules += ( "mod_proxy" )' > /etc/lighttpd/conf-enabled/86-wasm1090-extras-proxy.conf
    fi
    ln -sf ../conf-available/87-wasm1090-extras.conf /etc/lighttpd/conf-enabled/87-wasm1090-extras.conf
    systemctl restart lighttpd
fi
systemctl daemon-reload
systemctl enable wasm1090-extras
systemctl enable --now wasm1090-flightlog-backup.timer
systemctl restart wasm1090-extras  # also after an update, so the new code runs
sleep 3
systemctl --no-pager --lines=5 status wasm1090-extras || true
