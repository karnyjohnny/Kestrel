# Kestrel

Nowy projekt: czysty, szybki klient GeForce NOW w C11/C++20.

Nazwa: **kobuz** — mały, szybki, wydajny drapieżnik.

## Co tu jest

```
Kestrel/
├─ docs/
│  ├─ WELCOME.md       <- pierwsza wiadomość dla nowego agenta
│  └─ LOGS_GUIDE.md    <- opis logów i narzędzie do ich analizy
├─ tools/
│  ├─ clauncher/       <- launcher Python (logowanie, token, kolejka, sesja)
│  ├─ telemetry_tools/ <- analizator logów
│  └─ run_clauncher.py / run_helper.py
└─ probe_kit/          <- wszystko w jednym folderze
   ├─ stream_probe.exe
   ├─ start.bat / start.ps1 / run_30m.bat / run_30m.ps1 / helper.bat
   ├─ clauncher/, state/
   └─ telemetry_dump/  <- logi z sesji testowej (~2,65 GB)
```

## Od czego zacząć

1. Przeczytaj `docs/WELCOME.md`.
2. Przeczytaj `docs/LOGS_GUIDE.md` i uruchom analizator opisany w tym pliku.
3. Przeczytaj `probe_kit/README.md`, żeby wiedzieć, jak odpalić launcher.

Sprzęt, historia i parametry nie są podane w gotowej formie — zbadaj je sam
i wyciągnij wnioski z logów.
