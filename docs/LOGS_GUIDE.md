# Przewodnik po logach

Masz do dyspozycji zrzut z działającej sesji diagnostycznej. To Twoje jedyne
źródło wiedzy o protokole. Nie zakładaj niczego poza tym, co widać w logach.

## Gdzie są logi

```
Kestrel/probe_kit/telemetry_dump/
```

15 plików, łącznie ~2,65 GB z 30-minutowej sesji. Katalog jest duży —
nie wczytuj plików do pamięci w całości. Używaj narzędzia poniżej.

## Format wspólny

Wszystkie pliki oprócz JSON/JSONL zaczynają się od:

```
t_us,t_ns,dt_us <treść>
```

- `t_us` — mikrosekundy od startu procesu,
- `t_ns` — nanosekundy od startu procesu,
- `dt_us` — delta od poprzedniego wpisu.

Dla plików CSV pierwsza linia to nagłówek kolumn.

## Pliki

| Plik | Co zawiera |
|---|---|
| `00_manifest.json` | start sesji, lista plików, jednostki czasu |
| `01_lifecycle_and_state_machine.log` | przejścia stanów, kolejność kroków |
| `02_auth_and_http_signaling.jsonl` | pełne żądania/odpowiedzi HTTP, nagłówki, tokeny |
| `03_webrtc_sdp_ice.log` | surowy SDP, ramki WebSocket, negocjacja |
| `04_udp_raw_packets_timing.csv` | każdy datagram: kierunek, rozmiar, typ, hex, timing |
| `05_video_rtp_headers_and_nal.log` | nagłówki RTP, rozszerzenia GS, granice klatek, IDR |
| `06_input_channel_bytes.log` | pakiety wejściowe bajt po bajcie z interwałami |
| `07_crypto_and_handshakes.log` | parametry kryptograficzne negocjacji |
| `08_crypto_material_and_keys.log` | surowy materiał kluczowy (SECRET — lokalnie) |
| `09_nvst_handoff.json` | pełne dane przekazania sesji |
| `10_nack_fec_recovery.csv` | NACK, FEC, reorder, potwierdzenia ramek |
| `11_audio_opus.log` | pakiety Opus, stan kolejki audio |
| `12_thread_stage_timing.csv` | czasy etapów dekodowania i prezentacji |
| `13_transport_events.log` | zdarzenia transportu |
| `14_extra_observations.log` | obserwacje dodatkowe |

Pliki `08`, `09` i `02` zawierają tajemnice (tokeny, klucze). Są lokalne —
nie publikuj ich nigdzie.

## Jak to ogarnąć

Z katalogu `Kestrel` uruchom:

```powershell
python tools\telemetry_tools\analyze.py all --dir probe_kit\telemetry_dump
python tools\telemetry_tools\analyze.py health --dir probe_kit\telemetry_dump
python tools\telemetry_tools\analyze.py timeline --dir probe_kit\telemetry_dump
python tools\telemetry_tools\analyze.py packets --dir probe_kit\telemetry_dump --limit 50
python tools\telemetry_tools\analyze.py stalls --dir probe_kit\telemetry_dump --threshold 1000000
python tools\telemetry_tools\analyze.py http --dir probe_kit\telemetry_dump
```

`all` zapisuje `ANALYSIS.md` i `analysis.json` w katalogu ze zrzutem.
Skrypt jest strumieniowy i nie ładuje 2,65 GB do RAM.

Na początek przeczytaj `ANALYSIS.md` — zwłaszcza sekcję „Zdrowie sesji":
liczby ramek, potwierdzeń, NACK, błędów kryptografii, luk w numerach ramek
i przerw w czasie. Potem przejdź do konkretnych plików i hexdumpów.

Uwaga: logi rosną dopiero przy zamknięciu procesu (buforowanie). Nie analizuj
sesji, która jeszcze trwa.

Pełna telemetria jest narzędziem do odkrywania protokołu, nie docelowym
trybem pracy klienta. Własny kod projektuj tak, żeby nie zapisywał każdego
pakietu na dysk w gorącej pętli.
