#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Analiza logow testu live — jeden plik, zero zaleznosci.

Uzycie:
    python tools\analyze_test.py captures\test_new_4ms_1

Wynik: <katalog>/analysis.md + krotki wydruk w konsoli.
Dane z: kobuz_debug/{input,video,lifecycle,audio}.log i <katalog>/kobuz.log.
"""

from __future__ import annotations

import os
import re
import sys
from statistics import mean

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEBUG = os.path.join(ROOT, "kobuz_debug")


def read(path: str) -> list[str]:
    """Czyta UTF-8 albo UTF-16 (logi kobuza miewaja BOM UTF-16 LE)."""
    try:
        with open(path, "rb") as f:
            raw = f.read()
        if raw.startswith(b"\xff\xfe") or raw.startswith(b"\xfe\xff"):
            text = raw.decode("utf-16", errors="replace")
        else:
            text = raw.decode("utf-8", errors="replace")
        return text.splitlines()
    except OSError:
        return []


def after_comma(line: str) -> str:
    return line.split(",", 2)[-1] if "," in line else line


def numbers(pattern: str, text: str) -> float | None:
    m = re.search(pattern, text)
    return float(m.group(1)) if m else None


def summarize(values: list[float]) -> dict:
    if not values:
        return {"min": None, "avg": None, "max": None}
    ordered = sorted(values)
    return {
        "min": round(ordered[0], 2),
        "avg": round(mean(ordered), 2),
        "max": round(ordered[-1], 2),
    }


def analyze_input(lines: list[str]) -> dict:
    timing = [after_comma(x) for x in lines if re.search(r"\btiming\b", x)]
    active = [x for x in timing if (numbers(r"mouse_events=(\d+)", x) or 0) > 0]
    focus = [after_comma(x) for x in lines if re.search(r"\bfocus focused=", x)]
    transitions = []
    last = None
    for x in focus:
        state = numbers(r"focused=(\d+)", x)
        if state is not None and state != last:
            transitions.append((state, x))
            last = state
    keys = [
        "queue_to_pump_us_p50",
        "queue_to_pump_us_p95",
        "queue_to_pump_us_p99",
        "input_to_send_us_p50",
        "input_to_send_us_p95",
        "input_to_send_us_p99",
        "sctp_send_us_p95",
    ]
    worst = {k: summarize([v for v in (numbers(rf"{k}=(\d+)", x) for x in active) if v is not None])["max"] for k in keys}
    total_events = sum(int(numbers(r"mouse_events=(\d+)", x) or 0) for x in timing)
    total_packets = sum(int(numbers(r"mouse_packets=(\d+)", x) or 0) for x in timing)
    drops = sum(int(numbers(r"queue_drops=(\d+)", x) or 0) for x in timing)
    over_33 = sum(
        1
        for x in active
        for k in keys
        if (numbers(rf"{k}=(\d+)", x) or 0) > 33000
    )
    return {
        "timing_lines": len(timing),
        "active_lines": len(active),
        "mouse_events": total_events,
        "mouse_packets": total_packets,
        "queue_drops": drops,
        "over_33ms_samples": over_33,
        "worst_us": worst,
        "focus_transitions": len(transitions),
        "focus_final": int(last) if last is not None else None,
        "focus_events": len(focus),
    }


def analyze_video(lines: list[str]) -> dict:
    stats = [after_comma(x) for x in lines if "focus_stats" in x]
    kbps = [v for v in (numbers(r"rx_kbps=([\d.]+)", x) for x in stats) if v is not None]
    fps = [v for v in (numbers(r"frames_per_second=([\d.]+)", x) for x in stats) if v is not None]
    packets = [int(v) for v in (numbers(r"packets=(\d+)", x) for x in stats) if v is not None]
    auth = [int(v) for v in (numbers(r"authenticated=(\d+)", x) for x in stats) if v is not None]
    rejected = [int(v) for v in (numbers(r"rejected=(\d+)", x) for x in stats) if v is not None]
    focus_states = [v for v in (numbers(r"focused=(\d+)", x) for x in stats) if v is not None]
    transitions = sum(1 for a, b in zip(focus_states, focus_states[1:]) if a != b)
    return {
        "samples": len(stats),
        "rx_kbps": summarize(kbps),
        "fps": summarize(fps),
        "packets_final": packets[-1] if packets else None,
        "auth_final": auth[-1] if auth else None,
        "rejected_final": rejected[-1] if rejected else None,
        "focus_transitions": transitions,
        "focus_final": int(focus_states[-1]) if focus_states else None,
    }


def analyze_console(lines: list[str]) -> dict:
    out: dict = {}
    for x in lines:
        if x.startswith("Podsumowanie:") and "pakietow" in x:
            out["video_summary"] = x
        if x.startswith("Podsumowanie audio:"):
            out["audio_summary"] = x
        m = re.search(r"live_input=(\d+)", x)
        if m:
            out["live_input"] = int(m.group(1))
        if "stats packets=" in x:
            out["last_stats"] = x.strip()
    return out


def analyze_lifecycle(lines: list[str]) -> dict:
    priorities = [after_comma(x) for x in lines if "thread_priority" in x]
    resume = [after_comma(x) for x in lines if re.search(r"resume|RESUME", x, re.I)]
    return {"priorities": priorities[-6:], "resume_events": resume[-6:]}


def render(cap_dir: str) -> str:
    inp = analyze_input(read(os.path.join(DEBUG, "input.log")))
    vid = analyze_video(read(os.path.join(DEBUG, "video.log")))
    life = analyze_lifecycle(read(os.path.join(DEBUG, "lifecycle.log")))
    con = analyze_console(read(os.path.join(cap_dir, "kobuz.log")))
    name = os.path.basename(os.path.normpath(cap_dir))

    L = [f"# Analiza logów — {name}", ""]
    L.append("## Input (kobuz_debug/input.log)")
    L.append("")
    L.append(f"- linie timing: {inp['timing_lines']}, z ruchem myszy: {inp['active_lines']}")
    L.append(f"- mouse_events: {inp['mouse_events']}, mouse_packets: {inp['mouse_packets']}")
    L.append(
        f"- queue_drops: {inp['queue_drops']}, próbek >33 ms: {inp['over_33ms_samples']}"
    )
    L.append(
        f"- focus: {inp['focus_transitions']} zmian, {inp['focus_events']} wpisów, końcowy focused={inp['focus_final']}"
    )
    L.append("")
    L.append("| Metryka | Najgorsza wartość (µs) | Kryterium |")
    L.append("|---|---:|---|")
    crit = {
        "queue_to_pump_us_p50": "< 8000 µs",
        "queue_to_pump_us_p95": "< 8000 µs",
        "queue_to_pump_us_p99": "< 16000 µs",
        "input_to_send_us_p50": "< 8000 µs",
        "input_to_send_us_p95": "< 8000 µs",
        "input_to_send_us_p99": "< 16000 µs",
        "sctp_send_us_p95": "informacyjne",
    }
    for k, v in inp["worst_us"].items():
        L.append(f"| {k} | {v if v is not None else '—'} | {crit[k]} |")
    L.append("")

    L.append("## Wideo (kobuz_debug/video.log)")
    L.append("")
    L.append(f"- próbki: {vid['samples']}")
    L.append(
        f"- rx_kbps min/avg/max: {vid['rx_kbps']['min']} / {vid['rx_kbps']['avg']} / {vid['rx_kbps']['max']}"
    )
    L.append(
        f"- FPS min/avg/max: {vid['fps']['min']} / {vid['fps']['avg']} / {vid['fps']['max']}"
    )
    L.append(
        f"- pakiety: {vid['packets_final']}, authenticated: {vid['auth_final']}, rejected: {vid['rejected_final']}"
    )
    L.append(
        f"- focus: {vid['focus_transitions']} zmian, końcowy focused={vid['focus_final']}"
    )
    L.append("")

    L.append("## Audio i konsola")
    L.append("")
    L.append(f"- {con.get('audio_summary', 'brak podsumowania audio')}")
    L.append(f"- {con.get('video_summary', 'brak podsumowania wideo')}")
    L.append(f"- live_input (końcowe): {con.get('live_input', '—')}")
    L.append(f"- ostatni wpis: {con.get('last_stats', '—')}")
    L.append("")

    L.append("## Priorytety wątków (kobuz_debug/lifecycle.log)")
    L.append("")
    for x in life["priorities"]:
        L.append(f"- {x}")
    if not life["priorities"]:
        L.append("- (brak wpisów)")
    L.append("")
    return "\n".join(L)


def main() -> None:
    if len(sys.argv) < 2:
        print("Uzycie: python tools\\analyze_test.py captures\\<katalog>")
        return
    cap = os.path.join(ROOT, sys.argv[1])
    text = render(cap)
    out = os.path.join(cap, "analysis.md")
    with open(out, "w", encoding="utf-8") as f:
        f.write(text)
    print(text)
    print(f"Zapisano: {out}")


if __name__ == "__main__":
    main()
