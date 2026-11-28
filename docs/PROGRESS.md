# Postęp prac — kobuz

| Data | Kamień | Status | Uwagi |
|---|---|---|---|
| 2026-11-26 | M0 lektura/analiza | ✅ | `PROTOCOL_FINDINGS.md`, analizator uruchomiony, `ANALYSIS.md` przeczytany; OpenNOW sklonowany do `reference/OpenNOW`; maszyna zmierzona |
| 2026-11-26 | M1 szkielet + parsery | ✅ | CMake/Ninja, GCC 16.2 C++20; `kobuz --selftest`, `ctest`, `kobuz --handoff` (również handoff wielodokumentowy) |
| 2026-11-27 | M2 RTSP/WS | ✅ | live OPTIONS/DESCRIBE/SETUP/ANNOUNCE=200, test mock + 3 żywe sesje |
| 2026-11-27 | M3a SRTP + AU | ✅ | `--srtp-check`: prefix plaintextu zgodny z logiem; wyprowadzenie kluczy zgodne z OpenNOW (fingerprint SHA-256 identyczny) |
| 2026-11-27 | M3b bramka PLAY (ICE/DTLS/SCTP) | ✅ | **PLAY 200, SCTP UP (8 kanałów), 7148/7148 pakietów SRTP, 598 AU, 0 odrzuconych** (bieg `captures/auto_kobuz_fixed2`) |
| 2026-11-27 | M3c dekod + prezentacja | ✅ | `tests/n3350_h264_bench`: **wszystkie 3 backendy widziane organoleptycznie**, 598 klatek @60 fps; D3D11VA 0,392 ms CPU/klatkę vs DXVA2 1,202 vs SW 5,957 (`docs/RENDER_BENCHMARK.md`) |
| 2026-11-27 | M3d renderer w kliencie | ✅ | `kobuz --play` — **gr widziana na żywo w oknie kobuza**: PLAY 200, SCTP UP, 594 AU, 7106/7106 uwierzytelnionych, rc=0 (`captures/auto_kobuz_play`) |
| 2026-11-28 | M4 audio RED/Opus/WASAPI | 🔄 częściowo | Eksporter DTLS-SRTP, RED/Opus i WASAPI z 10 ms pumpą gotowe; **SRTP audio z live sesji nie uwierzytelnia się** — trwają porównania z klientem Rust (szczegóły w `PROTOCOL_FINDINGS.md`) |
| 2026-11-28 | Overlay Ctrl+G | ✅ (kod) | F13 zamiast jiggle, pauza inputu, zegar od pierwszej klatki, `--free-tier`, RESUME/EXIT; 63574/63574 pakietów, 0 odrzuconych (`captures/auto_kobuz_overlay`) |
| 2026-11-27 | M5a anti-AFK + enkoder | ✅ | Port z `N3350Now`: golden testy myszy/klawisza/keepalive zielone; SID 6 (mysz, unordered PPID 53) / SID 0 (klawisze, przyciski, keepalive); jiggle/klikanie działają — **ale to nie jest dowód**, bo anti-AFK/makro działało też w poprzednich projektach |
| 2026-11-28 | M5b live input (Raw Input) | ✅ (transport) | `RegisterRawInputDevices` + `WM_INPUT`, fokus, mapowanie scancodów; koalescencja 16 ms + PR-SCTP TTL 300 ms: **22861 zdarzeń, 43822/43822 pakietów, 0 odrzuconych, brak close_notify**. Reakcja gry do potwierdzenia organoleptycznie |
| 2026-11-27 | SRTP rollover | ✅ | Poprawka `extended = ROC<<16\|seq`. Bieg z inputem: **229237/229237 pakietów uwierzytelnionych, 0 odrzuconych**, ~19625 AU — zawijanie 65536 przechodzi poprawnie |
| — | M6 3600 s stabilności | — | przetestowane 12 s |

## Jak uruchomić

```powershell
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
.\build\src\kobuz.exe --selftest
.\build\src\kobuz.exe --handoff probe_kit\telemetry_dump\09_nvst_handoff.json
```

## Ustalenia z M1

- `HidPacket` typu 7: `dx` BE i16 przy bajtach **4–5**, `dy` przy **6–7**
  (bajt 0 to typ, 1–3 zarezerwowane). W logach `06` widać to na parze
  `dx=0` vs `dx=1`.
- GS extension ma dokładny układ z `nvst.rs`: SPI = `(le32@0 >> 8) & 0xffffff`,
  `frame_index = le32@4`, `flags = le32@8 & 0x0f`, FEC z `le32@12`.
- `probe_kit/state/handoff.json` bywa sformatowany wieloliniowo, a zrzut
  `telemetry_dump/09_nvst_handoff.json` ma 4 dokumenty JSON po jednym na linię.
  Parser obsługuje oba warianty.

## Wznawianie sesji (2026-11-27)

Wzorzec: `KarnyNow/source/gfn-session-kit/gfn_session/machine.py`
(`SessionMachine.run(resume=True)`). Oryginał trzyma seat 1800 s;
**zmierzone okno dla kobuza to najwyżej ~120 s** — 3,3-minutowy handoff
również daje `WSS: WebSocket upgrade odrzucony, HTTP 404`. Domyślnie 300 s
zostaje jako górna granica parametru `-ReuseSeconds`, ale praktycznie
używamy 120 s.

- `tools/run_session.ps1 -Reuse`: gdy `handoff.json` ma < 300 s, pomija
  odświeżanie tokenu i kolejkę, uruchamia klienta od razu.
- `python tools/run_clauncher.py resume`: `PUT /v2/session/{id}` z
  `action:2` (fallback `GET`), sprawdzenie `alive()` i zapis świeżego
  handoffu. Automat woła to jako fallback, gdy kolejka nie wyda seatu
  (`status=0`, `errorCode=1`).
- Seat z `errorCode=1` i `connectionInfo=null` jest martwy — nie da się
  go podłączyć (zmierzone `clauncher status`).

## Prezentacja — pułapka vsync (potwierdzona w docs)

`N3350Now/docs/REVERSE_ENGINEERING_BLUEPRINT.md:256` i
`docs/research/fullscreen-and-input.md:19`: **`Present(1,0)`/vsync był
odrzucony po incydencie z 30-min sesją** — przy utracie focusu okna
blokował główną pętlę (著名ny freeze). Live używa `Present(0, DXGI_PRESENT(0))`.
Benchmark `tools/bench_render` również musi używać `Present(0,0)` i własnego
taktowania `Sleep`, inaczej vsync fałszuje pomiar i może zablokować pętlę.

## Narzędzia diagnostyczne

- `python tools/kat_stun.py [pcap] [nat|icecheck|nominated]` — test KAT
  żądań STUN przeciwko działającemu probe’owi.
- `python tools/analyze_stun_sequence.py [pcap]` — timeline ICE/DTLS.
- `tools/run_captured_session.ps1` — automat + przechwyt pktmon. Uwaga:
  pktmon przy obecnych filtrach zapisuje 0 pakietów (wymaga uprawnień
  lub innego interfejsu) — nie polegać na nim bez weryfikacji.

### Kamień M4/M6 — stan po sesji 180 s (2026-11-28)

`captures/auto_kobuz_final_long2`: **rc=0**, 56 391/56 391 pakietów wideo,
10 589 AU, 0 odrzuconych; audio 36 160/36 160 SRTP, 36 158 Opus
zdekodowanych, `decerr=0`, 0 crashy. Obraz organoleptycznie idealny, bez
narastających artefaktów. Dźwięk dekoduje się poprawnie po przywróceniu
kolejności RED z C11 i usunięciu `memcpy` w renderze WASAPI.

Pozostałe do strojenia: pre-roll rośnie 85 → 200 ms w 3 minuty i underruny
~64/3 min (cel: 60–80 ms i <10/min). To nie blokuje dźwięku, ale warto
porównać `kn_audio_feed_plan` z `artifacts/legacy/src/kn_audio.c`.

### Test 300 s — świat gry, dźwięk i obraz (2026-11-28)

`captures/auto_kobuz_world_audio`: **rc=0**, 114 636/114 636 pakietów wideo,
16 099 AU, 0 odrzuconych; audio 59 478/59 478 SRTP, 59 480 Opus,
`decerr=0`, 0 crashy. Użytkownik po kliknięciu Launch słyszał dźwięk menu
i klikania w ustawieniach z właściwym timingiem; glitch'i pojawiały się tylko
na starcie streamu i znikały po rozgrzaniu.

Do strojenia: pre-roll 85 → 200 ms i 104 underruny w 5 min
(zlecenie dla codespace w `docs/AI_HANDOFF.md`).
