# clauncher — uniwersalny launcher GFN (baza pod C11/C++20)

Samodzielny CLI w czystym Pythonie (wyłącznie standardowa biblioteka), który
przejął cały control-plane klienta: logowanie, token, kolejka, reklamy, RESUME,
przygotowanie handoffu i uruchomienie `stream_probe.exe`.

Nie zastępuje istniejącego GUI/TUI w `tools/python/gfn_launcher` — jest
**nową, minimalną bazą** dla nowego klienta C/C++ oraz szybkiego uruchamiania
sond diagnostycznych.

## Szybki start

```powershell
# z katalogu głównego repozytorium
python tools\run_clauncher.py games
python tools\run_clauncher.py login
python tools\run_clauncher.py run --game endfield --seconds 120 --probe target\release\stream_probe.exe
```

`run` bez parametrów wybiera Arknights: Endfield. Dostępne aliasy gier:
`endfield`, `107057914`, `wuthering`, `103053062` (pełna lista: `games`).

Jeśli nie chcesz jeszcze uruchamiać probe:

```powershell
python tools\run_clauncher.py run --game wuthering --no-launch
python tools\run_clauncher.py handoff --out tools\clauncher\state\handoff.json
```

## Komendy

| Komenda | Opis |
|---|---|
| `login` | OAuth device flow; drukuje URL i kod, czeka maks. 600 s |
| `token-info` | zredagowany widok tokenu (bez sekretów) |
| `games` | dwie kanoniczne gry |
| `run` | token → create → kolejka + reklamy → RESUME → handoff → `stream_probe.exe --attach` |
| `status` | status seatu |
| `release` | `DELETE /v2/session/{sid}` (bez tego następne create zwróci SESSION_LIMIT_EXCEEDED) |
| `handoff` | zapisuje JSON dla `--attach` |

Przydatne flagi `run`: `--seconds N`, `--probe PATH`, `--probe-arg FLAG`,
`--no-launch`, `--no-login`, `--release`.

## Pliki i stan

Wszystko w `tools/clauncher/state/` (gitignored):

| Plik | Zawartość |
|---|---|
| `token.json` | surowy `TokenBundle` (kompatybilny z Rust `session::store`) |
| `device.json` | stabilny `device_id` (kompatybilny z Rust) |
| `pending.json` | device code oczekujący na autoryzację (ważny 600 s) |
| `session.json` | ostatni seat + resumed + app_id |
| `handoff.json` | dokładny JSON podawany na stdin probe |
| `http_trace.jsonl` | pełny zrzut żądań i odpowiedzi HTTP (diagnostyka) |

Przy uruchamianiu probe launcher ustawia `GFN_SESSION_AUTH_DIR` na ten katalog —
dzięki temu `stream_probe.exe` czyta ten sam `token.json` bez kopiowania.

## Most dla C++

`python tools/run_helper.py` (albo `python -m clauncher.helper` z katalogu
`tools/`) komunikuje się jedną linią JSON na stdin/stdout:

```text
{"cmd":"ping"}
{"cmd":"games"}
{"cmd":"create","args":{"game":"endfield"}}
{"cmd":"status","args":{"session_id":"..."}}
{"cmd":"resume","args":{"game":"endfield"}}
{"cmd":"handoff"}
{"cmd":"launch","args":{"seconds":120}}
{"cmd":"release"}
{"cmd":"quit"}
```

Odpowiedź: `{"ok": true, "data": {...}}` albo `{"ok": false, "error": "..."}`.
Zdarzenia i logowanie logowania idą na stderr, więc protokół pozostaje czysty.

## Mapa modułów → port C

| Moduł | Odpowiednik w C11/C++20 |
|---|---|
| `net.py` | `http_client` (curl lub własny rustls/Schannel), stałe nagłówków BROWSER/NATIVE/GraphQL |
| `auth.py` | `auth.c` / `auth.cpp`: device flow, JWT decode (`exp`, `sub`), `client_token` → refresh, `service_token()` |
| `cloudmatch.py` | `cloudmatch.c`: `sessionRequestData`, polling, `ready()`, `AdFlow`, RESUME, release |
| `vast.py` | `vast.c`: prosty parser XML, max 3 wrappery, wybór mp4/webm ≤1280 px |
| `games.py` | stała tablica `game_entry_t[2]` |
| `state.py` | zapis `token.json`, `device.json`, `session.json` |
| `main.py` | `main.c`: maszyna stanów + wywołanie `stream_probe`/klienta C |
| `helper.py` | most JSON-liniowy (opcjonalny; alternatywa: bezpośredni handoff) |

Szczegóły pól i stałych wyciągnij z logów w `probe_kit/telemetry_dump/`
i z `docs/LOGS_GUIDE.md`.

## Uwaga o bezpieczeństwie

`token.json`, `session.json`, `handoff.json` i `http_trace.jsonl` zawierają
prawdziwe tokeny GFNJWT. Katalog jest gitignored — nie kopiuj tych plików do
repozytorium ani do dokumentacji.
