#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Próbnik CPU uruchamiany przez live_harness w momencie NOW.

Kończy, gdy pojawi się plik --stop. Zapisuje CSV co --interval sekund:
czas, CPU systemu %, PID kobuza, CPU kobuza (s, skumulowane), working set MB,
wątki, oraz top-5 procesów według skumulowanego czasu CPU.
Tylko standardowa biblioteka + tasklist.exe.
"""

from __future__ import annotations

import argparse
import csv
import ctypes
import datetime as dt
import os
import re
import subprocess
import time
from ctypes import wintypes


class FILETIME(ctypes.Structure):
    _fields_ = [("dwLowDateTime", wintypes.DWORD), ("dwHighDateTime", wintypes.DWORD)]


def ft_int(ft: FILETIME) -> int:
    return (ft.dwHighDateTime << 32) | ft.dwLowDateTime


def system_times() -> tuple[int, int]:
    idle, kernel, user = FILETIME(), FILETIME(), FILETIME()
    ok = ctypes.windll.kernel32.GetSystemTimes(
        ctypes.byref(idle), ctypes.byref(kernel), ctypes.byref(user)
    )
    if not ok:
        return 0, 0
    k, u, i = ft_int(kernel), ft_int(user), ft_int(idle)
    return k + u, i


def parse_clock(text: str) -> float:
    """'0:00:12.34' albo '00:00:12' -> sekundy."""
    try:
        parts = text.strip().replace(",", ".").split(":")
        if len(parts) == 3:
            return int(parts[0]) * 3600 + int(parts[1]) * 60 + float(parts[2])
        if len(parts) == 2:
            return int(parts[0]) * 60 + float(parts[1])
    except (ValueError, TypeError):
        pass
    return 0.0


def parse_mem(text: str) -> float:
    """'1 234 K' / '1 234 K' / 'N/A' -> MB."""
    digits = re.sub(r"\D", "", text or "")
    return round(int(digits) / 1024, 1) if digits else 0.0


def process_cpu_s(pid: str) -> float:
    """Skumulowany czas CPU procesu przez GetProcessTimes (100 ns -> s)."""
    try:
        proc_id = int(pid)
    except (ValueError, TypeError):
        return 0.0
    h = ctypes.windll.kernel32.OpenProcess(0x1000, False, proc_id)
    if not h:
        return 0.0
    try:
        created, exited, kernel, user = FILETIME(), FILETIME(), FILETIME(), FILETIME()
        ok = ctypes.windll.kernel32.GetProcessTimes(
            h,
            ctypes.byref(created), ctypes.byref(exited),
            ctypes.byref(kernel), ctypes.byref(user),
        )
        if ok:
            return round((ft_int(kernel) + ft_int(user)) / 10_000_000.0, 3)
    except Exception:  # noqa: BLE001
        pass
    finally:
        ctypes.windll.kernel32.CloseHandle(h)
    return 0.0


def processes() -> list[dict]:
    """tasklist daje nazwę/PID/RSS; CPU z Win32 (tasklist nie ma kolumny CPU)."""
    try:
        out = subprocess.run(
            ["tasklist", "/FO", "CSV", "/NH"],
            capture_output=True,
            text=True,
            timeout=8,
            creationflags=0x08000000,
        ).stdout
    except Exception:  # noqa: BLE001
        return []
    rows = []
    for line in out.splitlines():
        fields = next(csv.reader([line]), None)
        if not fields or len(fields) < 5:
            continue
        rows.append(
            {
                "name": fields[0],
                "pid": fields[1],
                "mem_mb": parse_mem(fields[4]),
                "cpu_s": process_cpu_s(fields[1]),
            }
        )
    return rows


class THREADENTRY32(ctypes.Structure):
    _fields_ = [
        ("dwSize", wintypes.DWORD),
        ("cntUsage", wintypes.DWORD),
        ("th32ThreadID", wintypes.DWORD),
        ("th32OwnerProcessID", wintypes.DWORD),
        ("tpBasePri", wintypes.LONG),
        ("tpDeltaPri", wintypes.LONG),
        ("dwFlags", wintypes.DWORD),
    ]


def process_details(pid: str) -> tuple[int, int]:
    """(liczba wątków, liczba handle'ów) przez Toolhelp32 / GetProcessHandleCount."""
    try:
        proc_id = int(pid)
    except (ValueError, TypeError):
        return 0, 0

    threads = 0
    try:
        snap = ctypes.windll.kernel32.CreateToolhelp32Snapshot(0x00000004, 0)
        if snap != -1:
            entry = THREADENTRY32()
            entry.dwSize = ctypes.sizeof(THREADENTRY32)
            if ctypes.windll.kernel32.Thread32First(snap, ctypes.byref(entry)):
                while True:
                    if entry.th32OwnerProcessID == proc_id:
                        threads += 1
                    if not ctypes.windll.kernel32.Thread32Next(snap, ctypes.byref(entry)):
                        break
            ctypes.windll.kernel32.CloseHandle(snap)
    except Exception:  # noqa: BLE001
        pass

    handles = 0
    try:
        h = ctypes.windll.kernel32.OpenProcess(0x1000, False, proc_id)
        if h:
            count = wintypes.DWORD()
            if ctypes.windll.kernel32.GetProcessHandleCount(h, ctypes.byref(count)):
                handles = int(count.value)
            ctypes.windll.kernel32.CloseHandle(h)
    except Exception:  # noqa: BLE001
        pass
    return threads, handles


def fmt_num(v: float) -> str:
    return f"{v:.2f}"


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", required=True)
    ap.add_argument("--stop", required=True)
    ap.add_argument("--interval", type=float, default=2.0)
    args = ap.parse_args()

    header = [
        "timestamp", "sys_cpu_pct", "kobuz_pid", "kobuz_cpu_s", "kobuz_ws_mb",
        "kobuz_threads", "kobuz_handles", "top1", "top1_cpu_s", "top2", "top2_cpu_s",
        "top3", "top3_cpu_s", "top4", "top4_cpu_s", "top5", "top5_cpu_s",
    ]
    new_file = not os.path.isfile(args.out)
    f = open(args.out, "a", encoding="utf-8", newline="")
    writer = csv.writer(f)
    if new_file:
        writer.writerow(header)
        f.flush()

    prev_total, prev_idle = system_times()
    while not os.path.isfile(args.stop):
        time.sleep(max(0.2, args.interval))
        total, idle = system_times()
        if prev_total and total > prev_total:
            sys_pct = 100.0 * (1.0 - (idle - prev_idle) / (total - prev_total))
        else:
            sys_pct = 0.0
        prev_total, prev_idle = total, idle

        procs = processes()
        kob = [p for p in procs if p["name"].lower().startswith("kobuz")]
        top = sorted(procs, key=lambda p: p["cpu_s"], reverse=True)[:5]
        row = [dt.datetime.now().isoformat(timespec="milliseconds"), fmt_num(sys_pct)]
        if kob:
            k = kob[0]
            threads, handles = process_details(k["pid"])
            row += [
                k["pid"], fmt_num(k["cpu_s"]), fmt_num(k["mem_mb"]),
                str(threads), str(handles),
            ]
        else:
            row += ["0", "0", "0", "0", "0"]
        for p in top:
            row += [p["name"], fmt_num(p["cpu_s"])]
        while len(row) < len(header):
            row += ["", "0"]
        writer.writerow(row[: len(header)])
        f.flush()
    f.close()


if __name__ == "__main__":
    main()
