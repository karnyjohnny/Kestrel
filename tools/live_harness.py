#!/usr/bin/env python3
# -*- coding: utf-8 -*-
r"""
Kobuz Live Test Harness — lekki stoper + raport debugowy do testow GFN.

Uruchom:
    python tools\live_harness.py

Zalety: jeden plik, tylko standardowa biblioteka (tkinter wbudowany w Python
na Windows). Zbiera: znacznik START STREAMU (data+godzina), 5 stoperow,
organoleptyke i notatki, a po kliknieciu "ZAPISZ RAPORT" produkuje pelny
dokument markdown + dane json w captures/<TEST_ID>_harness/.
"""

from __future__ import annotations

import datetime as dt
import glob
import json
import os
import subprocess
import time
import tkinter as tk
from tkinter import messagebox, scrolledtext, ttk

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CAPTURES = os.path.join(ROOT, "captures")
SYS_SCRIPT = os.path.join(ROOT, "tools", "collect_system_info.ps1")

DEFAULT_STOPS = [
    "Wejscie do swiata",
    "Pelny ruch L->P (skoki kursora)",
    "Gwalowne ruchy",
    "Dlugi plynny ruch",
    "Przejscie w tlo + powrot",
]


def stamp() -> str:
    """Data i godzina z milisekundami."""
    return dt.datetime.now().strftime("%Y-%m-%d %H:%M:%S.%f")[:-3]


def iso_now() -> str:
    return dt.datetime.now().isoformat(timespec="milliseconds")


def fmt(sec: float) -> str:
    return f"{sec:.2f}s"


class Stopwatch:
    """Jeden stoper. Przechowuje wszystkie przebiegi (start/stop)."""

    def __init__(self, name: str) -> None:
        self.name = name
        self.t0: float | None = None
        self.runs: list[dict] = []

    def start(self) -> None:
        self.t0 = time.perf_counter()

    def stop(self) -> float | None:
        if self.t0 is None:
            return None
        elapsed = time.perf_counter() - self.t0
        self.runs.append(
            {
                "start_wall": iso_now(),
                "stop_wall": iso_now(),
                "elapsed_s": round(elapsed, 3),
                "text": f"Stoper {fmt(elapsed)}",
            }
        )
        self.t0 = None
        return elapsed

    @property
    def last(self) -> str:
        if not self.runs:
            return "—"
        return self.runs[-1]["text"]

    @property
    def running(self) -> bool:
        return self.t0 is not None


class App:
    def __init__(self, root: tk.Tk) -> None:
        self.root = root
        root.title("Kobuz — Live Test Harness")
        root.geometry("1000x860")
        root.minsize(900, 760)

        self.t0_wall: str | None = None
        self.t0_mono: float | None = None
        self.events: list[str] = []
        self.watches: list[Stopwatch] = []
        self.vars: dict[str, tk.StringVar] = {}

        self._build()

    # ---------- UI ----------

    def _build(self) -> None:
        main = ttk.Frame(self.root, padding=10)
        main.pack(fill="both", expand=True)

        head = ttk.LabelFrame(main, text="Sesja", padding=8)
        head.pack(fill="x")

        self._entry(head, "Test ID", "1A", 0, 0, width=10)
        self._combo(
            head,
            "Zasilanie",
            ["zasilacz", "bateria"],
            "zasilacz",
            0,
            1,
            width=12,
        )
        self._combo(
            head,
            "Przegladrka",
            ["Chrome", "Edge", "Firefox", "brak"],
            "Chrome",
            0,
            2,
            width=12,
        )
        self._entry(head, "Inne aplikacje", "", 0, 3, width=24)

        now_frame = ttk.Frame(main, padding=(0, 8))
        now_frame.pack(fill="x")
        self.now_btn = tk.Button(
            now_frame,
            text="NOW — START STREAMU",
            bg="#b71c1c",
            fg="white",
            activebackground="#d32f2f",
            font=("Segoe UI", 12, "bold"),
            command=self.on_now,
        )
        self.now_btn.pack(side="left", ipadx=14, ipady=6)
        self.t0_label = ttk.Label(
            now_frame, text="T0: — (kliknij NOW w momencie Launch)", font=("Consolas", 10)
        )
        self.t0_label.pack(side="left", padx=14)

        stop_frame = ttk.LabelFrame(main, text="Stopery (START -> STOP)", padding=8)
        stop_frame.pack(fill="x", pady=(8, 0))
        ttk.Label(stop_frame, text="Nazwa", width=30).grid(row=0, column=0, sticky="w")
        ttk.Label(stop_frame, text="Sterowanie", width=20).grid(row=0, column=1, sticky="w")
        ttk.Label(stop_frame, text="Wynik", width=22).grid(row=0, column=2, sticky="w")

        for i, name in enumerate(DEFAULT_STOPS, start=1):
            w = Stopwatch(name)
            self.watches.append(w)
            name_var = tk.StringVar(value=name)
            self.vars[f"stop_name_{i}"] = name_var
            ttk.Entry(stop_frame, textvariable=name_var, width=36).grid(
                row=i, column=0, sticky="we", pady=2
            )
            btns = ttk.Frame(stop_frame)
            btns.grid(row=i, column=1, sticky="w", pady=2)
            ttk.Button(btns, text="START", width=8, command=lambda w=w: self.on_start(w)).pack(
                side="left", padx=(0, 4)
            )
            ttk.Button(btns, text="STOP", width=8, command=lambda w=w: self.on_stop(w)).pack(
                side="left"
            )
            res = ttk.Label(stop_frame, text=w.last, width=20, font=("Consolas", 10))
            res.grid(row=i, column=2, sticky="w", pady=2)
            w.result_widget = res

        org = ttk.LabelFrame(main, text="Organoleptyka (uzupelnij po teście)", padding=8)
        org.pack(fill="x", pady=(8, 0))

        self._combo(
            org,
            "Obraz na starcie",
            ["czysty", "rozmyty", "biale pasy", "czarne dziury", "nie widzialem"],
            "czysty",
            0,
            0,
        )
        self._combo(
            org,
            "Obraz w grze",
            ["ostry", "lekkie rozmycie", "glitch'e", "przycina"],
            "ostry",
            0,
            1,
        )
        self._combo(
            org,
            "Dzwiek",
            ["czysty", "charczy", "trzaski", "brak", "opozniony"],
            "czysty",
            0,
            2,
        )
        self._combo(
            org,
            "Timing dzwieku",
            ["w momencie ataku", "opozniony", "nie sprawdzalem"],
            "w momencie ataku",
            0,
            3,
        )
        self._entry(org, "Kursor L->P (ile skokow)", "0", 1, 0)
        self._combo(
            org,
            "Kursor szarpniecia",
            ["plynnie", "skacze", "czuc opoznienie"],
            "plynnie",
            1,
            1,
        )
        self._combo(
            org,
            "Kursor dlugi ruch",
            ["plynnie", "schodkowo", "czuc opoznienie"],
            "plynnie",
            1,
            2,
        )
        self._combo(
            org,
            "Kliki i scroll",
            ["zareagowaly", "opoznione", "nie zareagowaly"],
            "zareagowaly",
            1,
            3,
        )
        self._combo(
            org,
            "Fokus / background",
            [
                "brak testu",
                "skrypniecie <1s",
                "dluzsze skrypniecie",
                "spadek bitrate/ostrosci",
            ],
            "brak testu",
            2,
            0,
        )
        self._entry(org, "Uwagi organoleptyczne", "", 2, 1, width=48, colspan=3)

        notes = ttk.LabelFrame(main, text="Notatki z gry (wpisz eksperyment)", padding=8)
        notes.pack(fill="x", pady=(8, 0))
        self.notes = scrolledtext.ScrolledText(notes, height=4, font=("Consolas", 9))
        self.notes.pack(fill="x")

        logf = ttk.LabelFrame(main, text="Dziennik zdarzen (automatyczny)", padding=8)
        logf.pack(fill="both", expand=True, pady=(8, 0))
        self.log = scrolledtext.ScrolledText(logf, height=8, font=("Consolas", 9))
        self.log.pack(fill="both", expand=True)

        bottom = ttk.Frame(main, padding=(0, 8))
        bottom.pack(fill="x")
        ttk.Button(bottom, text="NOWY TEST (reset)", command=self.on_reset).pack(side="left")
        ttk.Button(bottom, text="ZAPISZ RAPORT", command=self.on_save).pack(
            side="left", padx=8
        )
        ttk.Button(bottom, text="Kopiuj sciezke raportu", command=self.on_copy).pack(
            side="left"
        )
        self.last_report = tk.StringVar(value="")
        ttk.Label(bottom, textvariable=self.last_report, font=("Consolas", 9)).pack(
            side="left", padx=10
        )

        self._log("Harness gotowy. Kliknij NOW w momencie uruchomienia streamu.")

    def _entry(
        self,
        parent,
        label: str,
        default: str,
        row: int,
        col: int,
        width: int = 18,
        colspan: int = 1,
    ) -> None:
        var = tk.StringVar(value=default)
        self.vars[label] = var
        ttk.Label(parent, text=label).grid(row=row, column=col, sticky="w")
        ttk.Entry(parent, textvariable=var, width=width).grid(
            row=row, column=col + 1, columnspan=colspan, sticky="we", padx=(6, 12)
        )

    def _combo(
        self,
        parent,
        label: str,
        values: list[str],
        default: str,
        row: int,
        col: int,
        width: int = 18,
    ) -> None:
        var = tk.StringVar(value=default)
        self.vars[label] = var
        ttk.Label(parent, text=label).grid(row=row, column=col, sticky="w")
        ttk.Combobox(
            parent,
            textvariable=var,
            values=values,
            state="readonly",
            width=width,
        ).grid(row=row, column=col + 1, sticky="we", padx=(6, 12))

    def _log(self, text: str) -> None:
        line = f"[{stamp()}] {text}"
        self.events.append(line)
        self.log.insert("end", line + "\n")
        self.log.see("end")

    def _v(self, key: str) -> str:
        return self.vars[key].get().strip()

    # ---------- Akcje ----------

    def on_now(self) -> None:
        self.t0_wall = iso_now()
        self.t0_mono = time.perf_counter()
        self.t0_label.configure(text=f"T0: {self.t0_wall}")
        self._log("NOW — START STREAMU (T0)")
        self.now_btn.configure(bg="#2e7d32", activebackground="#388e3c")

    def on_start(self, w: Stopwatch) -> None:
        w.start()
        self._log(f"START stopera: {self._wname(w)}")
        w.result_widget.configure(text="...biegnie", foreground="#1565c0")

    def on_stop(self, w: Stopwatch) -> None:
        value = w.stop()
        if value is None:
            self._log(f"STOP stopera (nie byl uruchomiony): {self._wname(w)}")
            return
        text = f"Stoper {fmt(value)}"
        w.result_widget.configure(text=text, foreground="black")
        self._log(f"STOP stopera: {self._wname(w)} -> {text} @ {iso_now()}")

    def _wname(self, w: Stopwatch) -> str:
        idx = self.watches.index(w) + 1
        return self.vars[f"stop_name_{idx}"].get().strip() or w.name

    def on_reset(self) -> None:
        if not messagebox.askyesno("Nowy test", "Wyczyscic wszystkie dane?"):
            return
        self.t0_wall = None
        self.t0_mono = None
        self.t0_label.configure(text="T0: — (kliknij NOW w momencie Launch)")
        self.now_btn.configure(bg="#b71c1c", activebackground="#d32f2f")
        self.events.clear()
        self.log.delete("1.0", "end")
        self.notes.delete("1.0", "end")
        for w in self.watches:
            w.t0 = None
            w.runs.clear()
            w.result_widget.configure(text="—", foreground="black")
        self.last_report.set("")
        self._log("Nowy test — stan wyczyszczony.")

    def on_copy(self) -> None:
        path = self.last_report.get()
        if not path:
            messagebox.showinfo("Kopiuj", "Najpierw zapisz raport.")
            return
        self.root.clipboard_clear()
        self.root.clipboard_append(path)
        self._log("Skopiowano sciezke raportu do schowka.")

    def on_save(self) -> None:
        test_id = self._v("Test ID") or "test"
        out_dir = os.path.join(CAPTURES, f"{test_id}_harness")
        os.makedirs(out_dir, exist_ok=True)
        report_path = os.path.join(out_dir, "report.md")
        json_path = os.path.join(out_dir, "data.json")

        total = (
            round(time.perf_counter() - self.t0_mono, 2)
            if self.t0_mono is not None
            else None
        )
        data = {
            "test_id": test_id,
            "generated": iso_now(),
            "t0": self.t0_wall,
            "session_seconds": total,
            "zasilanie": self._v("Zasilanie"),
            "przegladrka": self._v("Przegladrka"),
            "inne_aplikacje": self._v("Inne aplikacje"),
            "stopery": [
                {
                    "nazwa": self._wname(w),
                    "wynik": w.last,
                    "przebiegi": w.runs,
                }
                for w in self.watches
            ],
            "organoleptyka": {
                k: self._v(k)
                for k in [
                    "Obraz na starcie",
                    "Obraz w grze",
                    "Dzwiek",
                    "Timing dzwieku",
                    "Kursor L->P (ile skokow)",
                    "Kursor szarpniecia",
                    "Kursor dlugi ruch",
                    "Kliki i scroll",
                    "Fokus / background",
                    "Uwagi organoleptyczne",
                ]
            },
            "notatki": self.notes.get("1.0", "end").strip(),
            "dziennik": self.events,
        }

        with open(json_path, "w", encoding="utf-8") as f:
            json.dump(data, f, ensure_ascii=False, indent=2)

        sysinfo = self._system_info(out_dir)
        md = self._markdown(data, sysinfo)
        with open(report_path, "w", encoding="utf-8") as f:
            f.write(md)

        self.last_report.set(report_path)
        self._log(f"Zapisano raport: {report_path}")
        messagebox.showinfo(
            "Raport zapisany",
            f"Pliki:\n{report_path}\n{json_path}\n\nSciezka jest w schowku (przycisk obok).",
        )

    def _system_info(self, out_dir: str) -> str:
        """Uruchom istniejacy skrypt systemowy i wklej jego tresc do raportu."""
        if not os.path.isfile(SYS_SCRIPT):
            return "(brak tools/collect_system_info.ps1)"
        try:
            subprocess.run(
                [
                    "powershell",
                    "-NoProfile",
                    "-ExecutionPolicy",
                    "Bypass",
                    "-File",
                    SYS_SCRIPT,
                ],
                cwd=ROOT,
                capture_output=True,
                text=True,
                timeout=90,
            )
            files = glob.glob(os.path.join(CAPTURES, "system_info_*", "system.txt"))
            if not files:
                return "(skrypt uruchomiony, ale nie znaleziono system.txt)"
            newest = max(files, key=os.path.getmtime)
            with open(newest, "r", encoding="utf-8", errors="replace") as f:
                return f"Zrodlo: {newest}\n\n" + f.read()
        except Exception as exc:  # noqa: BLE001
            return f"(blad zbierania danych systemowych: {exc})"

    def _markdown(self, d: dict, sysinfo: str) -> str:
        o = d["organoleptyka"]
        lines: list[str] = []
        lines.append(f"# Raport testu live — {d['test_id']}")
        lines.append("")
        lines.append(f"Wygenerowano: {d['generated']}")
        lines.append(f"Start streamu (T0): {d['t0'] or 'nie zaznaczono'}")
        lines.append(
            f"Czas sesji (T0 -> zapis): {d['session_seconds'] if d['session_seconds'] is not None else '—'} s"
        )
        lines.append(
            f"Zasilanie: {d['zasilanie']} | Przegladrka: {d['przegladrka']} | "
            f"Inne aplikacje: {d['inne_aplikacje'] or 'brak'}"
        )
        lines.append("")
        lines.append("## Stopery")
        lines.append("")
        lines.append("| Stopper | Wynik | Przebiegi |")
        lines.append("|---|---|---|")
        for s in d["stopery"]:
            all_runs = ", ".join(r["text"] for r in s["przebiegi"]) or "—"
            lines.append(f"| {s['nazwa']} | {s['wynik']} | {all_runs} |")
        lines.append("")
        lines.append("Szczegoly (wall-clock):")
        lines.append("")
        for s in d["stopery"]:
            for r in s["przebiegi"]:
                lines.append(
                    f"- {s['nazwa']}: {r['text']} | start {r['start_wall']} | stop {r['stop_wall']}"
                )
        lines.append("")
        lines.append("## Organoleptyka")
        lines.append("")
        for k in [
            "Obraz na starcie",
            "Obraz w grze",
            "Dzwiek",
            "Timing dzwieku",
            "Kursor L->P (ile skokow)",
            "Kursor szarpniecia",
            "Kursor dlugi ruch",
            "Kliki i scroll",
            "Fokus / background",
            "Uwagi organoleptyczne",
        ]:
            lines.append(f"- **{k}**: {o[k] or '—'}")
        lines.append("")
        lines.append("## Notatki z gry")
        lines.append("")
        lines.append(d["notatki"] or "(brak)")
        lines.append("")
        lines.append("## Dziennik zdarzen")
        lines.append("")
        lines.extend(f"- {e}" for e in d["dziennik"])
        lines.append("")
        lines.append("## Dane systemowe")
        lines.append("")
        lines.append("```text")
        lines.append(sysinfo)
        lines.append("```")
        lines.append("")
        lines.append("Do zrobienia recznie: zrzut taskmgr (Wydajnosc -> CPU) oraz zrzust ")
        lines.append("ustawien zasilania Windows — zapisz w tym samym folderze.")
        lines.append("")
        lines.append("## Do uzupelnienia przez agenta (logi)")
        lines.append("")
        lines.append("- `input.log`: queue_to_pump_us p50/p95/p99, input_to_send_us p50/p95/p99,")
        lines.append("  sctp_send_us p95, mouse_packets, mouse_events, queue_drops,")
        lines.append("  focus changes, wartosci >33 ms.")
        lines.append("- `video.log`: rx_kbps, frames_per_second, authenticated, rejected, focused.")
        lines.append("- `audio.log`: RTP/RED/Opus, SRTP ok/bad, decerr, drop, underruns, preroll.")
        lines.append("- `lifecycle.log`: close_notify / RESUME.")
        lines.append("- Konsola co 1 s: live_input, pakiety i odrzucenia, FPS, underruny, preroll.")
        lines.append("")
        lines.append("Kryteria: queue_to_pump p95 < 8 ms, p99 < 16 ms; input_to_send p95 < 8 ms;")
        lines.append("queue_drops = 0; brak spadkow rx_kbps >20-30% przy utracie fokusu;")
        lines.append("brak spadkow prezentacji >33 ms; brak regresji dzwieku i obrazu.")
        lines.append("")
        return "\n".join(lines)


def main() -> None:
    root = tk.Tk()
    App(root)
    root.mainloop()


if __name__ == "__main__":
    main()
