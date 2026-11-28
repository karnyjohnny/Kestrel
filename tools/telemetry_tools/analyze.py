#!/usr/bin/env python3
"""Strumieniowy analizator zrzutów telemetrycznych stream_probe.exe.

Czyta pliki linia po linii — nie wczytuje całych zrzutów do pamięci (pełna
sesja 30 min to ~3 GB logów). Do ANALYSIS.md trafiają agregaty i próbki,
do analysis.json ograniczona liczba przykładów (domyślnie 200 na sink).

Użycie:
    python tools/telemetry_tools/analyze.py all --dir probe_kit/telemetry_dump
    python tools/telemetry_tools/analyze.py health --dir probe_kit/telemetry_dump
    python tools/telemetry_tools/analyze.py packets --dir ... --limit 20
    python tools/telemetry_tools/analyze.py timeline --dir ... --limit 200
"""

from __future__ import annotations

import argparse
import csv
import io
import json
import re
import statistics
import sys
from collections import Counter
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Iterable

PREFIX = re.compile(r"^(\d+),(\d+),(\d+)\s?")

LOG_FILES = {
    "lifecycle": "01_lifecycle_and_state_machine.log",
    "auth": "02_auth_and_http_signaling.jsonl",
    "signaling": "03_webrtc_sdp_ice.log",
    "udp": "04_udp_raw_packets_timing.csv",
    "video": "05_video_rtp_headers_and_nal.log",
    "input": "06_input_channel_bytes.log",
    "crypto": "07_crypto_and_handshakes.log",
    "keys": "08_crypto_material_and_keys.log",
    "handoff": "09_nvst_handoff.json",
    "recovery": "10_nack_fec_recovery.csv",
    "audio": "11_audio_opus.log",
    "timing": "12_thread_stage_timing.csv",
    "events": "13_transport_events.log",
    "extra": "14_extra_observations.log",
}

KEYWORDS = (
    "probe_start", "selected_game", "cloudmatch_", "sockets_reserved",
    "negotiation", "rtsp_play", "upstream_gate", "focus_change",
    "session_summary", "exit", "keyframe", "nack", "frame_ack",
    "reorder_result", "srtp_unprotect_failed", "InputReady",
    "TransportReady", "Dropped", "RecoveryNeeded", "SessionTimer",
    "ctrl_c", "seat_released", "RAW_SDP", "ANNOUNCE_SDP",
    "endpoint resolved", "srtp_material",
)


@dataclass
class Entry:
    t_us: int
    t_ns: int
    dt_us: int
    sink: str
    line: str
    fields: list[str] = field(default_factory=list)

    @property
    def seconds(self) -> float:
        return self.t_us / 1_000_000.0


@dataclass
class Dump:
    root: Path
    counts: Counter = field(default_factory=Counter)
    sizes: dict[str, int] = field(default_factory=dict)
    samples: dict[str, list[Entry]] = field(
        default_factory=lambda: {k: [] for k in (*LOG_FILES, "timeline")}
    )
    health: Counter = field(default_factory=Counter)
    udp_stats: dict[str, dict[str, Any]] = field(default_factory=dict)
    frame_ids: list[int] = field(default_factory=list)
    frame_gaps: list[int] = field(default_factory=list)
    auth_http: list[dict[str, Any]] = field(default_factory=list)
    summary_line: str = ""
    t_min: int = 0
    t_max: int = 0
    missing: list[str] = field(default_factory=list)


def parse_line(sink: str, line: str) -> Entry | None:
    match = PREFIX.match(line)
    if not match:
        return None
    t_us, t_ns, dt_us = (int(part) for part in match.groups())
    payload = line[match.end():]
    fields = next(csv.reader(io.StringIO(payload)), [])
    return Entry(t_us=t_us, t_ns=t_ns, dt_us=dt_us, sink=sink,
                 line=payload.rstrip("\n"), fields=fields)


def load(directory: Path, sample_limit: int = 200) -> Dump:
    dump = Dump(root=directory)
    udp_times: dict[str, list[int]] = {}
    udp_bytes: dict[str, int] = {}

    for sink, name in LOG_FILES.items():
        path = directory / name
        if not path.exists():
            dump.missing.append(name)
            continue
        dump.sizes[sink] = path.stat().st_size
        count = 0
        with path.open("r", encoding="utf-8", errors="replace", buffering=1 << 20) as handle:
            for line in handle:
                count += 1
                if sink == "auth" and len(dump.auth_http) < 5000:
                    try:
                        record = json.loads(line)
                        if record.get("event") in ("http_request", "http_response"):
                            dump.auth_http.append(record)
                        elif record.get("event") == "token_bundle_loaded":
                            dump.auth_http.append(record)
                    except ValueError:
                        pass

                stripped = line.strip()
                if stripped.startswith(("#", "t_us", "{", "[")) or not stripped:
                    continue

                entry = parse_line(sink, line)
                if entry is None:
                    continue
                if dump.t_min == 0:
                    dump.t_min = entry.t_us
                dump.t_max = max(dump.t_max, entry.t_us)

                if len(dump.samples[sink]) < sample_limit:
                    dump.samples[sink].append(entry)
                if any(keyword.lower() in entry.line.lower() for keyword in KEYWORDS):
                    if len(dump.samples["timeline"]) < 2000:
                        entry_timeline = Entry(entry.t_us, entry.t_ns, entry.dt_us, sink, entry.line, entry.fields)
                        dump.samples["timeline"].append(entry_timeline)

                text = entry.line
                if sink == "recovery":
                    if text.startswith("frame_ack,"):
                        dump.health["frame_ack"] += 1
                        match = re.search(r"frame=(\d+)", text)
                        if match:
                            dump.frame_ids.append(int(match.group(1)))
                    elif text.startswith("nack_request"):
                        dump.health["nack"] += 1
                    elif text.startswith("keyframe_request"):
                        dump.health["keyframe"] += 1
                    elif text.startswith("reorder_result"):
                        dump.health["reorder_result"] += 1
                    elif text.startswith("srtp_unprotect_failed"):
                        dump.health["srtp_fail"] += 1
                    elif text.startswith("video_packet_classify"):
                        dump.health["packet_classify"] += 1
                elif sink == "video":
                    if "srtp_unprotect_ok" in text:
                        dump.health["srtp_ok"] += 1
                    if "gs_extension" in text:
                        dump.health["gs_ext"] += 1
                    if "nal_scan" in text and "is_idr=true" in text:
                        dump.health["idr"] += 1
                    if "nal_scan" in text and "keyframe_flag=true" in text:
                        dump.health["keyframe_flag"] += 1
                elif sink == "audio":
                    if "opus_packet" in text:
                        dump.health["audio_packets"] += 1
                    if "opus_dropped" in text:
                        dump.health["audio_drops"] += 1
                elif sink == "input":
                    if text.startswith("TX "):
                        dump.health["input_raw"] += 1
                    if "TX_ENCAPSULATED" in text:
                        dump.health["input_encapsulated"] += 1
                elif sink == "lifecycle" and "session_summary" in text:
                    dump.summary_line = text

                if sink == "udp" and len(entry.fields) > 3:
                    # payload CSV (bez prefiksu t_us,t_ns,dt_us):
                    # 0=direction, 1=socket, 2=protocol, 3=bytes, ...
                    socket = entry.fields[1]
                    udp_times.setdefault(socket, []).append(entry.t_us)
                    try:
                        udp_bytes[socket] = udp_bytes.get(socket, 0) + int(entry.fields[3])
                    except ValueError:
                        pass

        dump.counts[sink] = count

    ids = sorted(dump.frame_ids)
    dump.frame_gaps = [b - a for a, b in zip(ids, ids[1:]) if b - a > 1]

    for socket, times in udp_times.items():
        deltas = [b - a for a, b in zip(times, times[1:]) if b >= a]
        if deltas:
            ordered = sorted(deltas)
            median = statistics.median(ordered)
            p95 = ordered[min(len(ordered) - 1, int(len(ordered) * 0.95))]
            maximum = ordered[-1]
        else:
            median = p95 = maximum = 0
        dump.udp_stats[socket] = {
            "packets": len(times),
            "bytes": udp_bytes.get(socket, 0),
            "median_us": median,
            "p95_us": p95,
            "max_us": maximum,
        }
    return dump


def hdr(title: str) -> str:
    return f"\n## {title}\n"


def section_summary(dump: Dump) -> str:
    out = [hdr("Podsumowanie plików")]
    out.append("| Plik | Linie | Bajty | Status |")
    out.append("|---|---:|---:|---|")
    for sink, name in LOG_FILES.items():
        size = dump.sizes.get(sink, 0)
        status = "OK" if sink in dump.sizes else "BRAK"
        out.append(f"| {name} | {dump.counts.get(sink, 0)} | {size} | {status} |")
    if dump.missing:
        out.append(f"\nBrakujące pliki: {', '.join(dump.missing)}")
    if dump.t_min:
        out.append(f"\nPierwszy wpis: t={dump.t_min} µs")
        out.append(f"Ostatni wpis: t={dump.t_max} µs")
        out.append(f"Czas objęty logami: {(dump.t_max - dump.t_min) / 1_000_000:.1f} s")
    return "\n".join(out)


def section_timeline(dump: Dump, limit: int = 120) -> str:
    out = [hdr("Oś czasu (kluczowe zdarzenia — próbka)")]
    out.append("| t [s] | sink | zdarzenie |")
    out.append("|---:|---|---|")
    entries = sorted(dump.samples.get("timeline", []), key=lambda e: e.t_us)[:limit]
    for entry in entries:
        text = entry.line.replace("|", "\\|")
        if len(text) > 160:
            text = text[:157] + "..."
        out.append(f"| {entry.seconds:.3f} | {entry.sink} | {text} |")
    return "\n".join(out)


def section_stalls(directory: Path, threshold_us: int = 1_000_000, limit: int = 25) -> str:
    """Skanuje surowe pliki i szuka przerw w znacznikach czasu > threshold."""
    out = [hdr(f"Stalle — przerwy w logach > {threshold_us / 1_000_000:.1f} s")]
    out.append("| plik | t przerwy [s] | długość [s] | poprzedni t [s] |")
    out.append("|---|---:|---:|---:|")
    found: list[tuple[str, int, int, int]] = []
    for sink in ("udp", "video", "recovery", "audio"):
        path = directory / LOG_FILES[sink]
        if not path.exists():
            continue
        previous = 0
        with path.open("r", encoding="utf-8", errors="replace", buffering=1 << 20) as handle:
            for line in handle:
                match = PREFIX.match(line)
                if not match:
                    continue
                current = int(match.group(1))
                if previous and current - previous > threshold_us:
                    found.append((sink, current - previous, current, previous))
                previous = current
    found.sort(key=lambda row: row[1], reverse=True)
    for sink, length, current, previous in found[:limit]:
        out.append(f"| {LOG_FILES[sink]} | {current / 1_000_000:.1f} | "
                   f"{length / 1_000_000:.2f} | {previous / 1_000_000:.1f} |")
    if not found:
        out.append("| — | — | — | — |")
    out.append(f"\nŁącznie przerw powyżej progu: {len(found)}")
    return "\n".join(out)


def section_udp(dump: Dump) -> str:
    out = [hdr("UDP / timing")]
    out.append("| socket | pakiety | bajty | dt mediana [µs] | dt p95 [µs] | dt max [µs] |")
    out.append("|---|---:|---:|---:|---:|---:|")
    for socket, stats in sorted(dump.udp_stats.items()):
        out.append(f"| {socket} | {stats['packets']} | {stats['bytes']} | "
                   f"{stats['median_us']:.0f} | {stats['p95_us']} | {stats['max_us']} |")
    return "\n".join(out)


def section_health(dump: Dump) -> str:
    out = [hdr("Zdrowie sesji (wnioski z sond)")]
    h = dump.health
    out.append(f"- SRTP plaintext (RX po deszyfracji): {h['srtp_ok']}")
    out.append(f"- Rozszerzenia GS 0x4753: {h['gs_ext']}")
    out.append(f"- Wykryte IDR: {h['idr']} (flaga keyframe z transportu: {h['keyframe_flag']})")
    out.append(f"- Frame ACK: {h['frame_ack']}, NACK: {h['nack']}, "
               f"keyframe requests: {h['keyframe']}")
    out.append(f"- Błędy SRTP: {h['srtp_fail']}")
    out.append(f"- Pakiety Opus: {h['audio_packets']}, odrzucone: {h['audio_drops']}")
    out.append(f"- Input surowy: {h['input_raw']}, po enkapsulacji: {h['input_encapsulated']}")
    if dump.frame_ids:
        gaps = dump.frame_gaps
        out.append(f"- Luki w numerach frame ACK: {len(gaps)} "
                   f"(max {max(gaps) if gaps else 0})")
        if gaps:
            out.append(f"  - >1: {len(gaps)}, >10: {sum(g > 10 for g in gaps)}, "
                       f">100: {sum(g > 100 for g in gaps)}, "
                       f"5 największych: {sorted(gaps, reverse=True)[:5]}")
    out.append(f"- Podsumowanie z probe: `{dump.summary_line or 'brak'}`")
    if h["frame_ack"] == 0:
        out.append("\n**UWAGA:** brak frame ACK — historycznie powoduje zatrzymanie strumienia.")
    if h["srtp_fail"] > 10:
        out.append("\n**UWAGA:** dużo błędów SRTP — sprawdź klucze i sniffing.")
    return "\n".join(out)


def section_http(dump: Dump, limit: int = 25) -> str:
    out = [hdr("HTTP / autoryzacja (skrót)")]
    requests = [r for r in dump.auth_http if r.get("event") == "http_request"]
    out.append(f"Liczba żądań HTTP (próbka): {len(requests)}")
    out.append("| metoda | URL |")
    out.append("|---|---|")
    for record in requests[:limit]:
        url = str(record.get("url", ""))
        if len(url) > 90:
            url = url[:87] + "..."
        out.append(f"| {record.get('method')} | {url} |")
    return "\n".join(out)


def section_packets(dump: Dump, limit: int = 20) -> str:
    out = [hdr("Pierwsze pakiety UDP (hex)")]
    out.append("| t [s] | socket | kierunek | typ | bytes | hex |")
    out.append("|---:|---|---|---|---:|---|")
    for entry in dump.samples.get("udp", [])[:limit]:
        fields = entry.fields
        if len(fields) < 11:
            continue
        direction, socket, protocol, size, src, dst, kind, seq, ts, flags, raw_hex = fields[:11]
        preview = raw_hex[:64] + ("..." if len(raw_hex) > 64 else "")
        out.append(f"| {entry.seconds:.3f} | {socket} | {direction} | {kind} | {size} | `{preview}` |")
    return "\n".join(out)


def build_report(dump: Dump) -> str:
    return "\n".join([
        "# Analiza zrzutu telemetrycznego stream_probe",
        "",
        f"Katalog: `{dump.root}`",
        section_summary(dump),
        section_health(dump),
        section_udp(dump),
        section_http(dump),
        section_packets(dump),
        section_timeline(dump),
        "\nWygenerowano przez `tools/telemetry_tools/analyze.py` (tryb strumieniowy).",
    ])


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("command", choices=["all", "summary", "timeline", "packets",
                                             "health", "http", "stalls"])
    parser.add_argument("--dir", default="probe_kit/telemetry_dump", type=Path)
    parser.add_argument("--limit", type=int, default=20)
    parser.add_argument("--sample", type=int, default=200, help="próbki na sink w trybie all")
    parser.add_argument("--threshold", type=int, default=1_000_000,
                        help="próg przerwy w stallaach [µs], domyślnie 1 s")
    args = parser.parse_args()

    if not args.dir.exists():
        print(f"Brak katalogu: {args.dir}", file=sys.stderr)
        return 1

    if args.command == "stalls":
        print(section_stalls(args.dir, args.threshold, args.limit))
        return 0

    dump = load(args.dir, args.sample)
    if args.command == "all":
        report = build_report(dump)
        target = args.dir / "ANALYSIS.md"
        target.write_text(report, encoding="utf-8")
        data = {
            name: [
                {"t_us": e.t_us, "t_ns": e.t_ns, "dt_us": e.dt_us, "line": e.line}
                for e in entries
            ]
            for name, entries in dump.samples.items() if entries
        }
        data["_health"] = dict(dump.health)
        (args.dir / "analysis.json").write_text(
            json.dumps(data, indent=2, ensure_ascii=False), encoding="utf-8")
        print(f"Zapisano: {target} i analysis.json")
        return 0

    functions = {
        "summary": lambda: section_summary(dump),
        "timeline": lambda: section_timeline(dump, args.limit),
        "packets": lambda: section_packets(dump, args.limit),
        "health": lambda: section_health(dump),
        "http": lambda: section_http(dump),
    }
    print(functions[args.command]())
    return 0


if __name__ == "__main__":
    sys.exit(main())
