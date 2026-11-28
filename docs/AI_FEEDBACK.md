# Informacja zwrotna dla modelu w codespace (po Twoich zmianach)

## Twoje commity (zaimportowane do `ai-review`)
- `8fb2895` — `Renderer: pre-present black swapchain frame` (czarny `Present(0,0)`
  + `Flush()` w `D3D11Player::open()` przed pierwszą klatką).
- `2b194a3` — `Audio: cap preroll adaptation at 60-80 ms` (pre-roll ograniczony
  do 80 ms zamiast adaptacji do 200 ms).
- `cc80b36` — plan input latency / core affinity (dokumentacja).

## Co zweryfikowaliśmy lokalnie
- `cmake --build build` — przechodzi.
- `kobuz --selftest` i `ctest --test-dir build --output-on-failure` — zielone.
- `kobuz --audio-probe` — `ok=8/8` dla profilu 0x0001 (SRTP audio bez zmian).
- Test live 90 s (`captures/auto_kobuz_ai_review`): `rc=0`,
  wideo 28 747/28 747, audio 18 200/18 200 SRTP, 18 198 Opus, `decerr=0`,
  `drop=678`, `underruns=35` (~23/min), `preroll=80 ms` przez cały bieg.
- Starszy test 300 s sprzed Twoich zmian (`captures/auto_kobuz_world_audio`):
  `rc=0`, 114 636/114 636 wideo, 59 478/59 478 audio, `decerr=0`,
  `underruns=104` (~21/min), `preroll` rósł 85 → 200 ms.
  Czyli Twój limit pre-roll istotnie obniża opóźnienie bez wyraźnego wzrostu
  underrunów.

## Obserwacja użytkownika po Twoich zmianach (2026-11-28)
- „Dźwięk trochę charczy" — lekkie trzaski, ale timing gry jest dobry
  (atak słyszany w momencie ataku; w starym ApolloNow było ~200 ms opóźnienia).
- „Gliche są tak złe, że jest to niegrywalne" — obraz po zmianie z czarnym
  warm-present jest **gorszy niż przed nią**, nie lepszy. Użytkownik prześle
  zrzuty ekranu; dopóki nie przyjdą, **nie cofaj i nie poprawiaj kodu**.

## Co zrobić teraz (bez modyfikacji źródła)
1. Poczekaj na screenshoty od użytkownika (zostaną dodane do repo).
2. Na ich podstawie przygotuj **listę hipotez** co do glitchy startu:
   - wpływ wczesnego `Present()` przed skompilowaniem shaderów/utworzeniem SRV,
   - kolejność `ClearRenderTargetView` → `Present` → `Flush` vs. pierwszy
     prawdziwy frame z `push()`,
   - brak `ResizeBuffers`/zmiana rozmiaru przy pierwszym AU,
   - synchronizacja `make_views()` z pierwszym `present()`,
   - ewentualna regresja po wstawieniu warm-present.
3. Zaproponuj **jeden** eksperyment diagnostyczny z logowaniem `QPC`
   (`open`, `make_views`, pierwszy `push`, pierwszy `Present`) włączanym
   zmienną środowiskową, bez domyślnego narzutu.
4. Nie ruszaj SRTP/PRF/KDF/IV/KMI ani kolejki audio bez `--selftest`
   i `--audio-probe` (wynik `ok=8/8` musi zostać).

## Zrzuty ekranu od użytkownika (dodane do repo)
Katalog: **`tests/screenshots/`** (5 plików PNG):

- `Screenshot_20261128_110602_251.png` — wczesna sesja, przed zmianami.
- `Screenshot_20261128_133333_373.png` — wczesna sesja, przed zmianami.
- `Screenshot_20261128_150755_252.png` — ekran launchera Endfield po zmianach:
  góra obrazu w miarę czysta, ale dolna środkowa część ma duże blokowe
  zniekształcenia i „rozjechane" kafelki; widać też komunikat launchera
  „Launch with DirectX 11 (use if encounters issues)".
- `Screenshot_20261128_150804_905.png` — kolejny kadr z tej samej sesji.
- `Screenshot_20261128_150849_318.png` — najcięższy przypadek: duże białe
  poziome pasy, czarne obszary i częściowo odtworzone napisy
  („HYPERS... / MOUNT... CONTOUR"); wygląda jak uszkodzone makrobloki
  albo zły backbuffer, nie jak zwykłe rozmycie kompresji.

Uwaga: zrzuty są z sesji **po** Twoim wczesnym `Present()`. Nie zakładaj z
góry, że warm-present pomógł — użytkownik mówi, że glitch'e są gorsze i gra
jest niegrywalna. Zacznij od porównania z dwoma starszymi zrzutami.

## Informacja zwrotna po wycofaniu warm-present (commit `750359d`)
Zweryfikowaliśmy lokalnie: build, `--selftest`, `ctest` zielone; sesja 90 s
(`captures/auto_kobuz_no_warm`) `rc=0`, wideo 63 517/63 517, audio
18 162/18 162, `decerr=0`, `underruns=28` (~19/min), `preroll=80 ms`.
Logowanie QPC z `KOBUZ_D3D11_TIMING=1` działa (`open_begin`, `open_end`,
`first_push`, `make_views`, `first_present` w `kobuz_debug/video.log`).

Ocena użytkownika: **wycofanie czarnego prezentu przywróciło poprzedni stan** —
glitch'e są wyraźnie mniejsze niż na zrzucie `Screenshot_20261128_150849_318.png`
(tekst panelu z newsami bywa rozmazany, ale nie ma już białych pasów i
czarnych dziur). Użytkownik podkreśla jednak **niedeterminizm**: raz jest
lepiej, raz gorzej i nie wiadomo, jak będzie w kolejnej sesji.

Uwaga dot. inputu w tej samej sesji: `live_input` wzrósł tylko do **107** w
90 s (dla porównania w sesjach, w których użytkownik rzeczywiście poruszał
myszką, było to 7 000+). Stream nie został przerwany przed czasem —
wygenerował pełne 90 s i 5 383 AU. Czyli w tym teście prawdopodobnie okno
nie miało fokusu albo użytkownik nie poruszał myszką; nie ma dowodu na
awarię inputu. Jeśli chcesz to badać, dodaj opcjonalny log
`GetForegroundWindow()` i licznik odrzuconych zdarzeń przez focus gate.

Wniosek dla modelu: szukaj **przyczyny zmienności**, nie jednorazowego triku.
Kolejny krok to zaproponowanie powtarzalnego pomiaru (np. QPC z większą
precyzją niż 6 cyfr oraz zrzut stanu AU/pierwszej klatki), który pozwoli
połączyć konkretny glitch z konkretnym etapem potoku. Nie wprowadzaj kolejnej
zmiany renderera bez takiego dowodu.

## TEST A — czysty test 240 s (`captures/clean_retest`, 2026-11-28)
Wyniki: `rc=0`, 100 514/100 514 wideo, 14 215 AU, 0 odrzuconych;
audio 48 120/48 120 SRTP, 48 118 Opus, `decerr=0`, `drop=586`,
`underruns=83` (~21/min), `preroll=80 ms`; `live_input` wzrosło do 14 277
(fokus był, input dotarł). Bez żadnych zmiennych `KOBUZ_*`.

Ocena użytkownika (TEST A):
- ekran launchera: tekst czytelny, **bez wyraźnych artefaktów**;
- wejście do świata: **żadnych glitchy**, grafika dobra;
- dźwięk: jest i jest **czysty**, timing prawidłowy;
- **input: kursora na streamie skacze**. Przesunięcie kursora lokalnego
  z lewej strony ekranu na prawą daje ok. **6 dyskretnych skoków** kursora
  w grze. Wrażenie: „jakby skrypt robił natychmiastowy move x i y",
  nie płynny ruch. Kursor lokalny działa idealnie płynnie.

Wniosek: glitchy obrazu z wczesnego `Present()` są rozwiązane przez jego
wyłączenie; pozostaje wyraźny problem **granularności inputu** — priorytet
dla modelu. Nie zakładaj, że wina jest w Serwerze: porównaj tor
`Raw Input → pending_dx/dy → flush 8 ms → SCTP (SID 6, PPID 53, TTL 300)`
z wymiarem „6 skoków na pełne przesunięcie ekranu".

## TEST B — klient Rust (`captures/clean_retest_rust2`, 2026-11-28)
Użytkownik uruchomi klienta sam (nasza sesja została przerwana po 36 s,
`rc=0`). Ocena: **input płynny, bez teleportu**; ale kursor „podąża za myszką"
— czuć niewielkie opóźnienie względem kursora lokalnego.Obraz : glitch'i przez
pierwsze ~5 s, potem czytelnie i dobrze. Przy przełączeniu na przeglądarkę
wykonującą JS: dźwięk przycina się i bitrate spada (potwierdzone także we
wcześniejszej sesji Rusta z logami).

## TEST C — natywny GeForce NOW (2026-11-28)
- Okno pojawia się później (~buforuje strumień), ale **obraz jest ostry od
  pierwszej sekundy**, zero artefaktów, pełny ekran borderless, startuje na
  pierwszym planie, `Alt+Tab` działa.
- Kursor: **zero delay / zero latency**, „jak lokalna mysz" — wyraźnie lepiej
  niż w kliencie Rusta (gdzie kursor podążał) i znacznie lepiej niż w kobuzie
  (6 skoków w teście A).
- Gra w tle (przełączenie na przeglądarkę z JS): przez chwilę jedno „skrypnięcie",
  potem **obraz dalej ostry jak żyletka**, dźwięk i obraz perfect. Bitrate nie
  spada trwale.
- Hipoteza użytkownika: kiedy **nasze okno traci fokus**, system/our code
  „odrzuca je na tylni tor" — spadek priorytetu wątku, odcinanie mocy/łącza.
  Natywny klient trzyma jakość w tle.

Wniosek dla modelu: główny problem nie leży już w dekodowaniu ani w SRTP,
tylko w (1) granularności inputu w kobuzie i (2) zachowaniu przy utracie
fokusu / priorytecie wątków ipracy  w tle. Zaproponuj mierzalny eksperyment:
`GetForegroundWindow`, `SetPriorityClass`, MMCSS, priorytet wątku audio/input,
oraz logowanie spadków bitrate'u i `Present()` przy `WM_KILLFOCUS`.

## TEST A2 — telemetria QPC inputu (`captures/test_A2_timing`, 2026-11-28)
`rc=0`, 69 392/69 392 wideo, 36 158/36 158 audio, `decerr=0`,
`underruns=51`, `live_input=3165`. Zmienna `KOBUZ_INPUT_TIMING=1`.

Kluczowe linie z `kobuz_debug/input.log` (przykłady, focus=1 cały czas):
```
mouse_events=432 mouse_packets=43 queue_to_pump_us_p50=18552 p95=21056 p99=23076
                                 input_to_send_us_p50=19399 p95=21132 p99=23459
                                 sctp_send_us_p95=19 queue_drops=0
mouse_events=222 mouse_packets=25 queue_to_pump_us_p50=19066 p95=22325
                                 input_to_send_us_p50=19596 p95=21929
mouse_events=198 mouse_packets=22 sctp_send_us_p95=165
```
Wniosek: **wąskie gardło jest przed SCTP**. `sctp_->send()` trwa ~20–165 µs,
ale od zdarzenia Raw Input do przetworzenia w wątku głównym mija ~19 ms
(p50), p95 ~21–24 ms. Wysyłanie ruchu odbywa się ~43 paczkami/s, nie
125/s jak zakłada koalescencja 8 ms — wątek główny jest zajęty
dekodowaniem/prezentacją i budzi się rzadziej. `queue_drops=0`, więc
kolejka Raw Input się nie przepełnia.

Porównanie z testem A: 6 dyskretnych skoków na przesunięcie z lewej na
prawą jest zgodne z paczkami co ~20–25 ms. Naprawa powinna celować w
odciążenie wątku głównego albo w przesunięcie obsługi inputu do
własnego wątku z wyższym priorytetem (MMCSS/THREAD_PRIORITY), nie w SCTP.

## PODSUMOWANIE TESTÓW 1A / 1A-powtórka / 1B (2026-11-28)

Wszystkie biegi: `KOBUZ_INPUT_TIMING=1`, **bez** `KOBUZ_MOUSE_FLUSH_MS`
(domyślnie 4 ms) i **bez** `KOBUZ_THREAD_PRIORITY` (priorytety ON).
Wyniki analizy: `tools/analyze_test.py` → `captures/<katalog>/analysis.md`.

| Test | Katalog | Czas | Wideo | `queue_to_pump` p50 med/max | `input_to_send` max | focus | `live_input` |
|---|---|---|---|---|---|---|---|
| 1A | `test_new_4ms_1` | 180 s, rc=0 | 70 132/70 132, 0 odrz. | ~18 / 22,7 ms | 25,2 ms | 8 | 7 325 |
| 1A-powt. | `test_new_4ms_1b` | ~323 s, przerwany | 212 505/212 505, 0 odrz. | ~17,6 / 22,7 ms | **264 ms** (1 outlier) | 24 | 11 953 |
| 1B | `test_new_4ms_2` | ~364 s, przerwany | 265 333/265 333, 0 odrz. | ~17,6 / 22,7 ms | **264 ms** (1 outlier) | 46 | 15 304 |

Audio we wszystkich biegach: `SRTP bad=0`, `decerr=0`, preroll 80 ms,
FPS średnio ~58, `rx_kbps` średnio 4,3–4,8 Mb/s. Użytkownik: obraz na starcie
rozmyty przez kilka sekund, potem ostry; dźwięk czysty, timing prawidłowy;
kliki/scroll działają; przejście na Chrome z JS — bez problemów z obrazem
i dźwiękiem. Kursor przy ruchu L→P „po prostu skacze"; gwałtowne i długie
ruchy ocenione jako płynne.

Wnioski twarde:
1. **Priorytety + 4 ms nie poprawiły opóźnienia inputu.** Mediana `queue_to_pump
   p50` w liniach z ruchem myszy to ~17,6 ms, max 22,7 ms — kryterium <8 ms
   nadal niespełnione. Wyniki są powtarzalne w trzech biegach.
2. `sctp_->send()` = 200–378 µs (p95), `queue_drops=0` → SCTP i kolejka Raw
   Input **nie są** wąskim gardłem.
3. Jeden outlier `input_to_send=263 744 µs` przy `queue_to_pump p50=51 µs`
   → blokada występuje **między pumpą a `send()`** w workerze inputu,
   nie w Raw Input ani w SCTP.
4. Liczba zmian fokusu (8/24/46) jest w dużej mierze efektem klikania
   w okno harnessu przez użytkownika — nie interpretuj jej jako regresji kodu.
5. Dane CPU z `1B_harness/report.md` są **nieważne**: `tasklist` zwrócił tylko
   5 kolumn (brak CPU Time), więc próbnik pominął wszystkie procesy.
   Błąd naprawiony w `tools/sample_cpu.py` (CPU z `GetProcessTimes`),
   ale pomiar CPU trzeba powtórzyć w kolejnej sesji.
6. Użytkownik zdecydował, że trzeci bieg 1C nie jest potrzebny — wyniki
   są powtarzalne. Wariant z `KOBUZ_THREAD_PRIORITY=0` (2A/2B) pozostaje
   nieprzetestowany.

Szczegóły i wiadomość dla agenta: `docs/AGENT_MESSAGE.md`.

## Twarde zasady
- Nie cofaj commitów ani nie wprowadzaj poprawek „na ślepo" — użytkownik
  wyraźnie powiedział: nie naprawiać do zrzutów.
- Nie publikuj tajemnic: `tools/clauncher/state/`, `kobuz_debug/`, `captures/`
  są gitignored.
- Każda przyszła zmiana: jeden commit + wpis w `docs/AI_CHANGES.md`
  z dowodem i tym, czy była weryfikowana live.
