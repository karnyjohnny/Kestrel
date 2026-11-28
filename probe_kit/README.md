# probe_kit — wszystko w jednym folderze

Samowystarczalny katalog uruchomieniowy: binarka `stream_probe.exe`, launcher,
stan i logi. Nie trzeba uruchamiać nic z katalogu `tools/` ani `target/`.

```
probe_kit/
  stream_probe.exe    <- kopia target/release/stream_probe.exe (lokalna, gitignored)
  run_clauncher.py    <- CLI launchera
  run_helper.py       <- most JSON-liniowy dla C++
  clauncher/          <- moduły Pythona (kopia tools/clauncher)
  start.bat / start.ps1 <- jeden klik: cały przepływ
  helper.bat          <- most JSON dla C++
  sync.ps1            <- odśwież kopię po zmianie kodu / rebuildzie
  state/              <- token.json, device.json, handoff.json, http_trace.jsonl (gitignored)
  telemetry_dump/     <- logi sond tworzone przy każdym uruchomieniu (gitignored)
```

## Uruchomienie (jedna komenda)

```bat
start.bat
start.bat --game wuthering --seconds 600 --release
start.bat --no-launch
start.bat login
start.bat games
start.bat token-info
start.bat status
start.bat release
```

W PowerShell: `.\start.ps1 --seconds 120`.

`start.bat` ustawia:
- `N3350_PROBE` = `stream_probe.exe` z tego folderu,
- `GFN_SESSION_AUTH_DIR` = `probe_kit\state` (ten sam format `token.json`
  i `device.json`, który czyta `stream_probe.exe`),
- `CLUNCHER_HTTP_TRACE_FILE` = `probe_kit\state\http_trace.jsonl`.

Domyślnie uruchamiana jest Arknights: Endfield (`107057914`) na 120 s.
Wyniki: `telemetry_dump/00_manifest.json` … `14_extra_observations.log`.

## Most dla C++

```bat
echo {"cmd":"ping"} | helper.bat
echo {"cmd":"games"} | helper.bat
echo {"cmd":"create","args":{"game":"endfield"}} | helper.bat
```

`helper.bat` przyjmuje komendy JSON na stdin i zwraca jedną odpowiedź JSON na
linię stdout (szczegóły: `clauncher/README.md`).

## Aktualizacja po zmianach

```powershell
.\sync.ps1
```

Skrypt kopiuje `tools/clauncher/*` oraz świeżo zbudowany
`target/release/stream_probe.exe` do tego katalogu. Wymagane, jeśli zmieniłeś
kod launchera lub przebudowałeś binarkę.

**Uwaga:** `stream_probe.exe`, `state/` i `telemetry_dump/` są w `.gitignore`.
Surowe tokeny i klucze SRTP z logów nie mogą być commitowane.
