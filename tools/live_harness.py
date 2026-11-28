#!/usr/bin/env python3
# -*- coding: utf-8 -*-
r"""
Kobuz Live Test Harness — lekki stoper + raport debugowy do testów GFN.

Uruchom:
    python tools\live_harness.py
albo:
    tools\live_harness.bat

Jeden plik, tylko standardowa biblioteka (tkinter). Okienko jest świadome
DPI (150% skalowanie w FHD), więc nie "puchnie" i nie ucina treści.
Zbiera: znacznik START STREAMU (data+godzina), 5 stoperów, organoleptykę,
notatki i dziennik zdarzeń; na końcu produkuje pełny raport markdown + JSON.
"""

from __future__ import annotations

import ctypes
import datetime as dt
import glob
import json
import os
import subprocess
import time
import tkinter as tk
from tkinter import messagebox, scrolledtext, simpledialog, ttk

# Windows 150% skalowanie: bez tego Tk rozciąga okno i ucina dolne wiersze.
try:
    ctypes.windll.shcore.SetProcessDpiAwareness(1)
except Exception:  # noqa: BLE001
    try:
        ctypes.windll.user32.SetProcessDPIAware()
    except Exception:  # noqa: BLE001
        pass

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CAPTURES = os.path.join(ROOT, "captures")
SYS_SCRIPT = os.path.join(ROOT, "tools", "collect_system_info.ps1")

DEFAULT_STOPS = [
    "Wejście do świata",
    "Pełny ruch L→P (skoki kursora)",
    "Gwałtowne ruchy",
    "Długi płynny ruch",
    "Przejście w tło + powrót",
]

LABEL_W = 24
CREATE_NO_WINDOW = 0x08000000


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
        self.start_wall: str | None = None
        self.runs: list[dict] = []

    def start(self) -> None:
        self.t0 = time.perf_counter()
        self.start_wall = iso_now()

    def add_manual(self, seconds: float) -> None:
        self.runs.append(
            {
                "start_wall": self.start_wall or "—",
                "stop_wall": iso_now(),
                "elapsed_s": round(seconds, 3),
                "text": f"Stoper {fmt(seconds)} (wpisano ręcznie)",
            }
        )

    def stop(self) -> float | None:
        if self.t0 is None:
            return None
        elapsed = time.perf_counter() - self.t0
        self.runs.append(
            {
                "start_wall": self.start_wall or iso_now(),
                "stop_wall": iso_now(),
                "elapsed_s": round(elapsed, 3),
                "text": f"Stoper {fmt(elapsed)}",
            }
        )
        self.t0 = None
        return elapsed

    @property
    def last(self) -> str:
        return self.runs[-1]["text"] if self.runs else "—"


class App:
    def __init__(self, root: tk.Tk) -> None:
        self.root = root
        root.title("Kobuz — Live Test Harness")
        root.geometry("920x700")
        root.minsize(820, 620)
        root.option_add("*Font", ("Segoe UI", 9))

        self.t0_wall: str | None = None
        self.t0_mono: float | None = None
        self.events: list[str] = []
        self.watches: list[Stopwatch] = []
        self.vars: dict[str, tk.StringVar] = {}
        self.sampler: subprocess.Popen | None = None
        self.cpu_csv: str | None = None
        self.cpu_stop: str | None = None

        self._build()

    # ---------- Pomocnicy układu ----------

    def _add_field(
        self, parent: ttk.Frame, row: int, label: str, widget: tk.Widget, col: int = 0
    ) -> None:
        """Jedno pole: etykieta w `col`, kontrolka w `col+1` — bez nakładania."""
        ttk.Label(parent, text=label, width=LABEL_W, anchor="w").grid(
            row=row, column=col, sticky="w", padx=(0, 6), pady=1
        )
        widget.grid(row=row, column=col + 1, sticky="ew", pady=1)
        parent.columnconfigure(col + 1, weight=1)

    def _entry(
        self,
        parent: ttk.Frame,
        row: int,
        key: str,
        default: str = "",
        width: int = 26,
        col: int = 0,
    ) -> None:
        var = tk.StringVar(value=default)
        self.vars[key] = var
        self._add_field(
            parent, row, key, ttk.Entry(parent, textvariable=var, width=width), col
        )

    def _combo(
        self,
        parent: ttk.Frame,
        row: int,
        key: str,
        values: list[str],
        default: str,
        col: int = 0,
    ) -> None:
        var = tk.StringVar(value=default)
        self.vars[key] = var
        self._add_field(
            parent,
            row,
            key,
            ttk.Combobox(parent, textvariable=var, values=values, state="readonly", width=24),
            col,
        )

    # ---------- UI ----------

    def _build(self) -> None:
        main = ttk.Frame(self.root, padding=(8, 6))
        main.pack(fill="both", expand=True)
        main.columnconfigure(0, weight=1, uniform="half")
        main.columnconfigure(1, weight=1, uniform="half")
        main.rowconfigure(3, weight=1)

        # --- Nagłówek: sesja + NOW ---
        head = ttk.LabelFrame(main, text="Sesja", padding=6)
        head.grid(row=0, column=0, columnspan=2, sticky="ew", pady=(0, 4))
        self._entry(head, 0, "Test ID", "1A", 10, col=0)
        self._combo(head, 0, "Zasilanie", ["zasilacz", "bateria"], "zasilacz", col=2)
        self._combo(
            head,
            1,
            "Przeglądarka",
            ["Chrome", "Edge", "Firefox", "brak"],
            "Chrome",
            col=0,
        )
        self._entry(head, 1, "Inne aplikacje", "", 22, col=2)
        self._entry(head, 2, "Uwagi organoleptyczne", "", 40, col=0)

        now_row = ttk.Frame(head)
        now_row.grid(row=3, column=0, columnspan=4, sticky="ew", pady=(4, 0))
        self.now_btn = tk.Button(
            now_row,
            text="NOW — START STREAMU",
            bg="#b71c1c",
            fg="white",
            activebackground="#d32f2f",
            font=("Segoe UI", 10, "bold"),
            command=self.on_now,
        )
        self.now_btn.pack(side="left", ipadx=12, ipady=3)
        self.t0_label = ttk.Label(now_row, text="T0: — (kliknij w momencie Launch)")
        self.t0_label.pack(side="left", padx=10)
        ttk.Label(
            now_row,
            text="Po kliknięciu w to okno wróć kliknięciem do gry — input działa tylko przy fokusie.",
            foreground="#b71c1c",
        ).pack(side="right")

        # --- Lewa kolumna: stopery ---
        stop_frame = ttk.LabelFrame(main, text="Stopery (START → STOP)", padding=6)
        stop_frame.grid(row=1, column=0, sticky="nsew", padx=(0, 4), pady=4)
        stop_frame.columnconfigure(0, weight=1)
        ttk.Label(stop_frame, text="Nazwa", width=30, anchor="w").grid(row=0, column=0, sticky="w")
        ttk.Label(stop_frame, text="Sterowanie (START/STOP lub MARK)", width=30, anchor="w").grid(
            row=0, column=1
        )
        ttk.Label(stop_frame, text="Wynik (kliknij = korekta)", width=24, anchor="w").grid(
            row=0, column=2
        )

        for i, name in enumerate(DEFAULT_STOPS, start=1):
            w = Stopwatch(name)
            self.watches.append(w)
            var = tk.StringVar(value=name)
            self.vars[f"stop_name_{i}"] = var
            ttk.Entry(stop_frame, textvariable=var, width=30).grid(
                row=i, column=0, sticky="ew", pady=2
            )
            btns = ttk.Frame(stop_frame)
            btns.grid(row=i, column=1, sticky="w", pady=2)
            ttk.Button(btns, text="START", width=7, command=lambda w=w: self.on_start(w)).pack(
                side="left", padx=(0, 3)
            )
            ttk.Button(btns, text="STOP", width=7, command=lambda w=w: self.on_stop(w)).pack(
                side="left"
            )
            ttk.Button(btns, text="MARK", width=7, command=lambda w=w: self.on_mark(w)).pack(
                side="left", padx=(3, 0)
            )
            res = ttk.Label(stop_frame, text=w.last, width=24, font=("Consolas", 9))
            res.grid(row=i, column=2, sticky="w", pady=2)
            res.bind("<Button-1>", lambda _e, w=w: self.on_correct(w))
            w.result_widget = res

        # --- Prawa kolumna: organoleptyka ---
        org = ttk.LabelFrame(main, text="Organoleptyka", padding=6)
        org.grid(row=1, column=1, sticky="nsew", padx=(4, 0), pady=4)
        org.columnconfigure(1, weight=1)
        self._combo(
            org, 0, "Obraz na starcie",
            ["czysty", "rozmyty", "białe pasy", "czarne dziury", "nie widziałem"], "czysty",
        )
        self._combo(
            org, 1, "Obraz w grze",
            ["ostry", "lekkie rozmycie", "glitch'e", "przycina"], "ostry",
        )
        self._combo(
            org, 2, "Dźwięk",
            ["czysty", "charczy", "trzaski", "brak", "opóźniony"], "czysty",
        )
        self._combo(
            org, 3, "Timing dźwięku",
            ["w momencie ataku", "opóźniony", "nie sprawdzałem"], "w momencie ataku",
        )
        self._entry(org, 4, "Kursor L→P (uwagi)", "", 16)
        self._combo(
            org, 5, "Kursor szarpnięcia",
            ["płynnie", "skacze", "czuć opóźnienie"], "płynnie",
        )
        self._combo(
            org, 6, "Kursor długi ruch",
            ["płynnie", "schodkowo", "czuć opóźnienie"], "płynnie",
        )
        self._combo(
            org, 7, "Kliki i scroll",
            ["zareagowały", "opóźnione", "nie zareagowały"], "zareagowały",
        )
        self._combo(
            org, 8, "Fokus / background",
            ["brak testu", "skrypnięcie <1s", "dłuższe skrypnięcie", "spadek bitrate/ostrości"],
            "brak testu",
        )

        # --- Notatki ---
        notes = ttk.LabelFrame(main, text="Notatki z gry (co dokładnie robiłeś)", padding=6)
        notes.grid(row=2, column=0, columnspan=2, sticky="ew", pady=4)
        self.notes = scrolledtext.ScrolledText(notes, height=3, font=("Consolas", 9))
        self.notes.pack(fill="x")

        # --- Dziennik ---
        logf = ttk.LabelFrame(main, text="Dziennik zdarzeń (automatyczny)", padding=6)
        logf.grid(row=3, column=0, columnspan=2, sticky="nsew", pady=4)
        self.log = scrolledtext.ScrolledText(logf, height=5, font=("Consolas", 9))
        self.log.pack(fill="both", expand=True)

        # --- Stopka ---
        bottom = ttk.Frame(main, padding=(0, 4))
        bottom.grid(row=4, column=0, columnspan=2, sticky="ew")
        ttk.Button(bottom, text="NOWY TEST (reset)", command=self.on_reset).pack(side="left")
        ttk.Button(bottom, text="ZAPISZ RAPORT", command=self.on_save).pack(side="left", padx=8)
        ttk.Button(bottom, text="Kopiuj ścieżkę", command=self.on_copy).pack(side="left")
        self.last_report = tk.StringVar(value="")
        ttk.Label(bottom, textvariable=self.last_report, font=("Consolas", 8)).pack(
            side="left", padx=10
        )

        self._log("Harness gotowy. NOW w momencie kliknięcia Launch.")

    # ---------- Akcje ----------

    def _log(self, text: str) -> None:
        line = f"[{stamp()}] {text}"
        self.events.append(line)
        self.log.insert("end", line + "\n")
        self.log.see("end")

    def _v(self, key: str) -> str:
        return self.vars[key].get().strip()

    def on_now(self) -> None:
        self.t0_wall = iso_now()
        self.t0_mono = time.perf_counter()
        self.t0_label.configure(text=f"T0: {self.t0_wall}")
        self._log("NOW — START STREAMU (T0)")
        self.now_btn.configure(bg="#2e7d32", activebackground="#388e3c")
        self._start_sampler()

    def _start_sampler(self) -> None:
        """Auto-próbnik CPU: kobuz, system i top procesy co 2 s."""
        test_id = self._v("Test ID") or "test"
        out_dir = os.path.join(CAPTURES, f"{test_id}_harness")
        os.makedirs(out_dir, exist_ok=True)
        self.cpu_csv = os.path.join(out_dir, "cpu_samples.csv")
        self.cpu_stop = os.path.join(out_dir, "cpu.stop")
        for p in (self.cpu_csv, self.cpu_stop):
            try:
                os.remove(p)
            except OSError:
                pass
        script = os.path.join(ROOT, "tools", "sample_cpu.py")
        if not os.path.isfile(script):
            self._log("Próbnik CPU: brak tools/sample_cpu.py")
            return
        try:
            self.sampler = subprocess.Popen(
                [
                    "python", script, "--out", self.cpu_csv,
                    "--stop", self.cpu_stop, "--interval", "2",
                ],
                cwd=ROOT,
                creationflags=CREATE_NO_WINDOW,
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
            )
            self._log(f"Próbnik CPU: start ({os.path.basename(self.cpu_csv)})")
        except Exception as exc:  # noqa: BLE001
            self._log(f"Próbnik CPU: błąd startu {exc}")

    def _stop_sampler(self) -> str:
        if self.sampler is None:
            return ""
        try:
            with open(self.cpu_stop, "w", encoding="ascii") as f:
                f.write("stop")
            self.sampler.wait(timeout=10)
        except Exception:  # noqa: BLE001
            try:
                self.sampler.terminate()
            except Exception:  # noqa: BLE001
                pass
        self.sampler = None
        self._log("Próbnik CPU: stop")
        return self.cpu_csv or ""

    @staticmethod
    def _cpu_section(path: str) -> str:
        if not path or not os.path.isfile(path):
            return "(brak próbek CPU)"
        with open(path, "r", encoding="utf-8", errors="replace") as f:
            lines = [x.strip() for x in f if x.strip()]
        if len(lines) < 2:
            return "(próbnik CPU nie zebrał danych)"
        sys_vals, kob_vals, ws_vals, th_vals = [], [], [], []
        for line in lines[1:]:
            p = line.split(",")
            if len(p) < 7:
                continue
            try:
                sys_vals.append(float(p[1]))
                kob_vals.append(float(p[3]))
                ws_vals.append(float(p[4]))
                th_vals.append(float(p[5]))
            except ValueError:
                continue
        def rng(v: list[float]) -> str:
            return f"min {min(v):.2f} / avg {sum(v)/len(v):.2f} / max {max(v):.2f}" if v else "—"
        out = [
            f"Próbki: {len(lines)-1} (co 2 s). Plik: {path}",
            f"- CPU systemu %: {rng(sys_vals)}",
            f"- CPU kobuz (s, skumulowane): {rng(kob_vals)}",
            f"- Working set kobuz (MB): {rng(ws_vals)}",
            f"- Wątki kobuz: {rng(th_vals)}",
            "",
            "Ostatnie 20 próbek (CSV):",
            "```csv",
            "\n".join(lines[-20:]),
            "```",
        ]
        return "\n".join(out)

    def on_start(self, w: Stopwatch) -> None:
        w.start()
        self._log(f"START stopera: {self._wname(w)}")
        w.result_widget.configure(text="…biegnie", foreground="#1565c0")

    def on_stop(self, w: Stopwatch) -> None:
        value = w.stop()
        if value is None:
            self._log(f"STOP stopera (nie był uruchomiony): {self._wname(w)}")
            return
        text = f"Stoper {fmt(value)}"
        w.result_widget.configure(text=text, foreground="black")
        self._log(f"STOP stopera: {self._wname(w)} → {text} @ {iso_now()}")

    def on_mark(self, w: Stopwatch) -> None:
        """Jednoklikowy znacznik czasu — bez liczenia skoków i bez stoperów."""
        wall = iso_now()
        if self.t0_mono is not None:
            t_plus = time.perf_counter() - self.t0_mono
            label = f"T+{t_plus:.2f}s @ {wall[11:]}"
        else:
            t_plus = 0.0
            label = f"@ {wall[11:]} (bez NOW)"
        w.runs.append(
            {
                "start_wall": self.t0_wall or "—",
                "stop_wall": wall,
                "elapsed_s": round(t_plus, 3),
                "text": label,
            }
        )
        w.result_widget.configure(text=label, foreground="#6a1b9a")
        self._log(f"ZNACZNIK: {self._wname(w)} → {label}")

    def on_correct(self, w: Stopwatch) -> None:
        """Ręczne wpisanie wyniku, gdy zapomniano kliknąć STOP."""
        value = simpledialog.askfloat(
            "Korekta stopera",
            f"Wpisz wynik w sekundach dla:\n{self._wname(w)}",
            parent=self.root,
            minvalue=0.0,
        )
        if value is None:
            return
        w.add_manual(value)
        w.result_widget.configure(text=w.last, foreground="#6a1b9a")
        self._log(f"KOREKTA stopera: {self._wname(w)} → {w.last}")

    def _wname(self, w: Stopwatch) -> str:
        idx = self.watches.index(w) + 1
        return self.vars[f"stop_name_{idx}"].get().strip() or w.name

    def on_reset(self) -> None:
        if not messagebox.askyesno("Nowy test", "Wyczyścić wszystkie dane?"):
            return
        self._stop_sampler()
        self.t0_wall = None
        self.t0_mono = None
        self.t0_label.configure(text="T0: — (kliknij w momencie Launch)")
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
        self._log("Skopiowano ścieżkę raportu do schowka.")

    def on_save(self) -> None:
        test_id = self._v("Test ID") or "test"
        out_dir = os.path.join(CAPTURES, f"{test_id}_harness")
        os.makedirs(out_dir, exist_ok=True)
        report_path = os.path.join(out_dir, "report.md")
        json_path = os.path.join(out_dir, "data.json")

        total = round(time.perf_counter() - self.t0_mono, 2) if self.t0_mono else None
        cpu_csv = self._stop_sampler()
        cpu_section = self._cpu_section(cpu_csv)
        data = {
            "cpu_csv": cpu_csv,
            "test_id": test_id,
            "generated": iso_now(),
            "t0": self.t0_wall,
            "session_seconds": total,
            "zasilanie": self._v("Zasilanie"),
            "przegladrka": self._v("Przeglądarka"),
            "inne_aplikacje": self._v("Inne aplikacje"),
            "stopery": [
                {"nazwa": self._wname(w), "wynik": w.last, "przebiegi": w.runs}
                for w in self.watches
            ],
            "organoleptyka": {
                k: self._v(k)
                for k in [
                    "Obraz na starcie", "Obraz w grze", "Dźwięk", "Timing dźwięku",
                    "Kursor L→P (uwagi)", "Kursor szarpnięcia", "Kursor długi ruch",
                    "Kliki i scroll", "Fokus / background", "Uwagi organoleptyczne",
                ]
            },
            "notatki": self.notes.get("1.0", "end").strip(),
            "dziennik": self.events,
        }

        with open(json_path, "w", encoding="utf-8") as f:
            json.dump(data, f, ensure_ascii=False, indent=2)
        sysinfo = self._system_info(out_dir)
        with open(report_path, "w", encoding="utf-8") as f:
            f.write(self._markdown(data, sysinfo, cpu_section))

        self.last_report.set(report_path)
        self._log(f"Zapisano raport: {report_path}")
        messagebox.showinfo(
            "Raport zapisany",
            f"Pliki:\n{report_path}\n{json_path}\n\nŚcieżka jest w schowku.",
        )

    def _system_info(self, out_dir: str) -> str:
        if not os.path.isfile(SYS_SCRIPT):
            return "(brak tools/collect_system_info.ps1)"
        try:
            subprocess.run(
                ["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", SYS_SCRIPT],
                cwd=ROOT, capture_output=True, text=True, timeout=90,
            )
            files = glob.glob(os.path.join(CAPTURES, "system_info_*", "system.txt"))
            if not files:
                return "(skrypt uruchomiony, ale nie znaleziono system.txt)"
            newest = max(files, key=os.path.getmtime)
            with open(newest, "r", encoding="utf-8", errors="replace") as f:
                return f"Źródło: {newest}\n\n" + f.read()
        except Exception as exc:  # noqa: BLE001
            return f"(błąd zbierania danych systemowych: {exc})"

    def _markdown(self, d: dict, sysinfo: str, cpu_section: str) -> str:
        o = d["organoleptyka"]
        keys = [
            "Obraz na starcie", "Obraz w grze", "Dźwięk", "Timing dźwięku",
            "Kursor L→P (uwagi)", "Kursor szarpnięcia", "Kursor długi ruch",
            "Kliki i scroll", "Fokus / background", "Uwagi organoleptyczne",
        ]
        L = [
            f"# Raport testu live — {d['test_id']}",
            "",
            f"Wygenerowano: {d['generated']}",
            f"Start streamu (T0): {d['t0'] or 'nie zaznaczono'}",
            f"Czas sesji (T0 → zapis): {d['session_seconds'] if d['session_seconds'] is not None else '—'} s",
            f"Zasilanie: {d['zasilanie']} | Przeglądarka: {d['przegladrka']} | Inne aplikacje: {d['inne_aplikacje'] or 'brak'}",
            "",
            "## Stopery",
            "",
            "| Stopper | Wynik | Przebiegi |",
            "|---|---|---|",
        ]
        for s in d["stopery"]:
            all_runs = ", ".join(r["text"] for r in s["przebiegi"]) or "—"
            L.append(f"| {s['nazwa']} | {s['wynik']} | {all_runs} |")
        L.append("")
        L.append("Szczegóły (wall-clock):")
        L.append("")
        for s in d["stopery"]:
            for r in s["przebiegi"]:
                L.append(
                    f"- {s['nazwa']}: {r['text']} | start {r['start_wall']} | stop {r['stop_wall']}"
                )
        L += ["", "## Organoleptyka", ""]
        L += [f"- **{k}**: {o[k] or '—'}" for k in keys]
        L += ["", "## Notatki z gry", "", d["notatki"] or "(brak)", ""]
        L += ["## Dziennik zdarzeń", ""]
        L += [f"- {e}" for e in d["dziennik"]]
        L += ["", "## Dane systemowe", "", "```text", sysinfo, "```", ""]
        L += ["## CPU w trakcie sesji (auto, co 2 s)", "", cpu_section, ""]
        L += [
            "Do zrobienia ręcznie: zrzut taskmgr (Wydajność → CPU) oraz zrzut ustawień",
            "zasilania Windows — zapisz w tym samym folderze.",
            "",
            "## Do uzupełnienia przez agenta (logi)",
            "",
            "- `input.log`: queue_to_pump_us p50/p95/p99, input_to_send_us p50/p95/p99,",
            "  sctp_send_us p95, mouse_packets, mouse_events, queue_drops, focus changes, próbki >33 ms.",
            "- `video.log`: rx_kbps, frames_per_second, authenticated, rejected, focused.",
            "- `audio.log`: RTP/RED/Opus, SRTP ok/bad, decerr, drop, underruns, preroll.",
            "- `lifecycle.log`: close_notify / RESUME, priorytety wątków.",
            "- Konsola co 1 s: live_input, pakiety i odrzucenia, FPS, underruny, preroll.",
            "",
            "Kryteria: queue_to_pump p95 < 8 ms, p99 < 16 ms; input_to_send p95 < 8 ms;",
            "queue_drops = 0; brak spadków rx_kbps >20–30% przy utracie fokusu;",
            "brak spadków prezentacji >33 ms; brak regresji dźwięku i obrazu.",
            "",
        ]
        return "\n".join(L)


def main() -> None:
    root = tk.Tk()
    App(root)
    root.mainloop()


if __name__ == "__main__":
    main()
