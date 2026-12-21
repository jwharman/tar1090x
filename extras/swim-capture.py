#!/usr/bin/env python3
"""Connects to an FAA SWIM (SCDS) queue and saves examples of each kind of
message, to see what a subscription delivers.

    sudo bash -c 'set -a; . /etc/default/wasm1090-extras; \
        /opt/wasm1090-extras-venv/bin/python swim-capture.py STDDS 180 /var/lib/wasm1090-extras/swim-samples'

Arguments: the feed name used in the settings (SWIM_<NAME>_URL, _VPN, _USER,
_QUEUE, _PASSWORD), seconds to listen, and the folder for the examples. It
keeps up to 5 messages of each kind (the XML root element and the message
type the feed gives) and prints how many of each arrived. Messages
taken from the queue are acknowledged, so they are gone from it.
"""
import collections
import os
import re
import sys
import time

from solace.messaging.config.transport_security_strategy import TLS
from solace.messaging.messaging_service import MessagingService
from solace.messaging.resources.queue import Queue


def main():
    name = sys.argv[1].upper() if len(sys.argv) > 1 else "STDDS"
    secs = float(sys.argv[2]) if len(sys.argv) > 2 else 120
    out = sys.argv[3] if len(sys.argv) > 3 else "swim-samples"
    env = lambda k: os.environ.get(f"SWIM_{name}_{k}", "").strip()
    url, vpn, user, queue, pw = env("URL"), env("VPN"), env("USER"), env("QUEUE"), env("PASSWORD")
    if not (url and vpn and user and queue and pw):
        sys.exit(f"set SWIM_{name}_URL, _VPN, _USER, _QUEUE and _PASSWORD in /etc/default/wasm1090-extras")
    os.makedirs(out, exist_ok=True)
    svc = (MessagingService.builder()
           .from_properties({
               "solace.messaging.transport.host": url,
               "solace.messaging.service.vpn-name": vpn,
               "solace.messaging.authentication.scheme.basic.username": user,
               "solace.messaging.authentication.scheme.basic.password": pw,
           })
           .with_transport_security_strategy(TLS.create().with_certificate_validation(
               ignore_expiration=False, validate_server_name=True, trust_store_file_path="/etc/ssl/certs"))
           .build())
    svc.connect()
    print("connected to", url, vpn, flush=True)
    rx = svc.create_persistent_message_receiver_builder().with_message_auto_acknowledgement().build(
        Queue.durable_exclusive_queue(queue))
    rx.start()
    counts, sizes = collections.Counter(), collections.Counter()
    end = time.time() + secs
    while time.time() < end:
        m = rx.receive_message(2000)
        if m is None:
            continue
        body = m.get_payload_as_string()
        if body is None:
            raw = m.get_payload_as_bytes() or b""
            body = raw.decode("utf-8", "replace")
        props = m.get_properties() or {}
        root = re.search(r"<(?:\w+:)?(\w+)[\s>]", re.sub(r"<\?.*?\?>", "", body[:400], flags=re.S))
        kind = (root.group(1) if root else "unknown")
        mtype = props.get("FDPS_MessageType") or props.get("msgType") or props.get("mex") or ""
        if mtype:
            kind = f"{kind}-{mtype}"
        if "<flightPlan" in body and "TATrack" in kind:
            kind += "-withFP"
        counts[kind] += 1
        sizes[kind] += len(body)
        if counts[kind] <= 5:
            with open(os.path.join(out, f"{kind}_{counts[kind]}.xml"), "w") as f:
                f.write(body)
            with open(os.path.join(out, f"{kind}_{counts[kind]}.props"), "w") as f:
                f.write(repr(props))
    rx.terminate()
    svc.disconnect()
    for k, n in counts.most_common():
        print(f"{k:40s} {n:7d} messages, {sizes[k] / max(n, 1):8.0f} bytes each")


if __name__ == "__main__":
    main()
