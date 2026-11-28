#!/usr/bin/env python3
"""KAT dla warstwy STUN.

Buduje Binding Request naszym kodem (kobuz --stun-kat) z tymi samymi
poświadczeniami i transaction_id co działający klient Rust i porównuje
bajty. Jeśli wynik to "KAT: ZGODNY", format wiadomości, USERNAME,
MESSAGE-INTEGRITY (HMAC-SHA1) i FINGERPRINT (CRC32) są wykluczone jako
przyczyna braku odpowiedzi SCTP.

Użycie:
    python tools/kat_stun.py [captures/probe_handshake.pcapng]

Wymaga tshark w PATH oraz zbudowanego build/src/kobuz.exe.
"""

import json
import pathlib
import struct
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
PCAP = pathlib.Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / "captures" / "probe_handshake.pcapng"
WANTED_MODE = sys.argv[2] if len(sys.argv) > 2 else None
DUMP = ROOT / "probe_kit" / "telemetry_dump" / "09_nvst_handoff.json"
KOBUZ = ROOT / "build" / "src" / "kobuz.exe"
TSHARK_FIELDS = ("frame.number", "stun.att.username", "udp.payload")


def credentials_from_dump():
    """Zbiera unikalne zestawy poświadczeń z telemetrii probe'a."""
    keys = (
        "localIceUsernameFragment", "localIcePassword",
        "remoteIceUsernameFragment", "remoteIcePassword",
        "bundleNattRemoteUsername", "pingPayload",
    )
    found = []
    for line in DUMP.read_text(encoding="utf-8", errors="replace").splitlines():
        if not line.strip():
            continue
        doc = json.loads(line)
        if not all(k in doc for k in keys):
            continue
        item = {k: str(doc[k]) for k in keys}
        if item not in found:
            found.append(item)
    return found


def request_variant(payload_hex):
    """Zwraca (tryb, priorytet_hex, tie_hex) wyczytane z przechwytu."""
    wire = bytes.fromhex(payload_hex)
    attrs = {}
    off = 20
    while off + 4 <= len(wire):
        kind, length = struct.unpack_from("!HH", wire, off)
        attrs[kind] = wire[off + 4:off + 4 + length]
        off += 4 + ((length + 3) // 4) * 4
    mode = "nominated" if 0x0025 in attrs else ("icecheck" if 0x0024 in attrs else "nat")
    priority = attrs.get(0x0024, b"\x6e\x00\x01\xff").hex()
    tie = attrs.get(0x802A, b"\x42" * 8).hex()
    return mode, priority, tie


def binding_requests():
    """Zwraca (numer ramki, username, hex payloadu) dla żądań STUN binding."""
    result = subprocess.run(
        ["tshark", "-r", str(PCAP), "-Y", "stun.type==0x0001",
         "-T", "fields", "-e", TSHARK_FIELDS[0], "-e", TSHARK_FIELDS[1], "-e", TSHARK_FIELDS[2]],
        capture_output=True, text=True, encoding="utf-8", errors="replace",
    )
    if result.returncode != 0:
        raise SystemExit(f"tshark nie powiódł się: {result.stderr.strip()}")
    rows = []
    for line in result.stdout.splitlines():
        cols = line.split("\t")
        if len(cols) < 3 or not cols[2].strip():
            continue
        rows.append((cols[0], cols[1].strip(), cols[2].replace(":", "").strip()))
    return rows


def main():
    print(f"PCAP: {PCAP.name}")
    creds = credentials_from_dump()
    frames = binding_requests()
    print(f"telemetria: {len(creds)} zestawów poświadczeń, zrzut: {len(frames)} żądań binding")

    matched = 0
    tested = 0
    seen_payloads = set()
    for number, username, payload in frames:
        # Jeden przypadek na unikalny payload wystarczy - raport ma byc czytelny.
        if tested >= 5:
            break
        if payload in seen_payloads:
            continue
        seen_payloads.add(payload)
        for item in creds:
            expected = f"{item['remoteIceUsernameFragment']}:{item['localIceUsernameFragment']}"
            if username != expected:
                continue
            matched += 1
            mode, priority, tie = request_variant(payload)
            if WANTED_MODE and mode != WANTED_MODE:
                continue
            tested += 1
            print(f"\nramka {number}: USERNAME={username} tryb={mode} prio={priority} tie={tie}")
            with tempfile.TemporaryDirectory(prefix="kobuz_kat_") as tmp:
                handoff = pathlib.Path(tmp) / "creds.json"
                handoff.write_text(json.dumps(item), encoding="utf-8")
                result = subprocess.run(
                    [str(KOBUZ), "--stun-kat", str(handoff), payload, mode, priority, tie],
                    capture_output=True, text=True, encoding="utf-8", errors="replace",
                )
                print(result.stdout.strip())
                if result.stderr.strip():
                    print("stderr:", result.stderr.strip())
            break
    if matched == 0:
        print("\nBrak dopasowania - sprawdź, czy zrzut pochodzi z tej samej sesji co telemetria.")
    return 0 if matched else 4


if __name__ == "__main__":
    sys.exit(main())
