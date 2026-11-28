#!/usr/bin/env python3
"""Timeline STUN/DTLS z zrzutu: który tryb ICE kiedy leci i kiedy serwer
zaczyna wysyłać dane. Użycie: python tools/analyze_stun_sequence.py [pcap]
"""

import pathlib
import struct
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
PCAP = pathlib.Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / "captures" / "probe_handshake.pcapng"

K_USERNAME = 0x0006
K_PRIORITY = 0x0024
K_USE_CANDIDATE = 0x0025
K_MI = 0x0008
K_ICE_CONTROLLING = 0x802A
K_FINGERPRINT = 0x8028


def attrs(payload):
    out = {}
    off = 20
    while off + 4 <= len(payload):
        kind, length = struct.unpack_from("!HH", payload, off)
        value = payload[off + 4:off + 4 + length]
        out[kind] = value
        off += 4 + ((length + 3) // 4) * 4
    return out


def mode_of(payload):
    a = attrs(payload)
    if K_USE_CANDIDATE in a:
        return "nominated"
    if K_PRIORITY in a or K_ICE_CONTROLLING in a:
        return "icecheck"
    return "nat"


def main():
    result = subprocess.run(
        ["tshark", "-r", str(PCAP), "-T", "fields",
         "-e", "frame.number", "-e", "frame.time_relative",
         "-e", "ip.src", "-e", "udp.srcport", "-e", "udp.dstport", "-e", "udp.payload"],
        capture_output=True, text=True, encoding="utf-8", errors="replace",
    )
    if result.returncode != 0:
        raise SystemExit(result.stderr.strip())

    first = {}
    counts = {}
    dtls_first = {}
    for line in result.stdout.splitlines():
        cols = line.split("\t")
        if len(cols) < 6:
            continue
        frame, rel, src, sport, dport, hexpayload = cols[:6]
        try:
            wire = bytes.fromhex(hexpayload.replace(":", ""))
        except ValueError:
            continue
        if len(wire) < 20 or wire[4:8] != b"\x21\x12\xa4\x42":
            if len(wire) >= 1 and wire[0] in (20, 21, 22, 23):
                dtls_first.setdefault((wire[0], src, sport), (frame, rel))
            continue
        stype = struct.unpack_from("!H", wire)[0]
        if stype != 0x0001:  # tylko żądania
            continue
        m = mode_of(wire)
        counts[m] = counts.get(m, 0) + 1
        if m not in first:
            a = attrs(wire)
            username = a.get(K_USERNAME, b"").decode("ascii", errors="replace")
            prio = a.get(K_PRIORITY, b"").hex()
            tie = a.get(K_ICE_CONTROLLING, b"").hex()
            first[m] = (frame, rel, src, sport, dport, username, prio, tie)

    print(f"PCAP: {PCAP.name}")
    print("żądania binding wg trybu:", counts)
    for m in ("nat", "icecheck", "nominated"):
        if m in first:
            f, t, s, sp, dp, u, prio, tie = first[m]
            print(f"  pierwszy {m:9s}: ramka {f} t={t} {s}:{sp}->{dp} user={u} prio={prio} tie={tie}")
    print("pierwsze rekordy DTLS wg (typ, źródło, port):")
    for key, (f, t) in sorted(dtls_first.items()):
        print(f"  typ={key[0]} {key[1]}:{key[2]} ramka {f} t={t}")


if __name__ == "__main__":
    main()
