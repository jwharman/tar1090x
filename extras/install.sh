#!/bin/bash
# Installs tar1090x-extras: the service, its settings file and the lighttpd alias.
#   sudo bash extras/install.sh
set -e
cd "$(dirname "$0")"
install -d /usr/local/share/tar1090/extras
install -m 0755 tar1090x-extras.py /usr/local/share/tar1090/extras/
install -m 0644 tar1090x-extras.service /etc/systemd/system/
if [[ ! -f /etc/default/tar1090x-extras ]]; then
    install -m 0600 tar1090x-extras.default /etc/default/tar1090x-extras
    echo "settings: /etc/default/tar1090x-extras (alerts and the aggregator comparison are off until set there)"
fi
if [[ -d /etc/lighttpd/conf-enabled ]]; then
    install -m 0644 87-tar1090x-extras.conf /etc/lighttpd/conf-available/
    ln -sf ../conf-available/87-tar1090x-extras.conf /etc/lighttpd/conf-enabled/87-tar1090x-extras.conf
    systemctl restart lighttpd
fi
systemctl daemon-reload
systemctl enable --now tar1090x-extras
sleep 3
systemctl --no-pager --lines=5 status tar1090x-extras || true
