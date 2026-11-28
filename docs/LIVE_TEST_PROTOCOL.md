# Protokół testów live — kobuz / NVST (standard)

Cel: powtarzalne dane, nie zgadywanie. **Zmieniamy jedną zmienną naraz.**
Nie włączamy affinity, dopóki nie skończymy Testu 1 i 2.

## 0. Warunki wstępne (agent przed każdym testem)

```powershell
git pull
cmake --build build
.\build\src\kobuz.exe --selftest
ctest --test-dir build --output-on-failure
```

Zmienne środowiskowe ustawiane są **tylko** przez agenta przed odpaleniem
`run_session.ps1`. Użytkownik nic nie zmienia w konsoli.

## 0b. Pomiar czasu — live harness (użytkownik)

Uruchom `tools\live_harness.bat` (lub `python tools\live_harness.py`) na początku
każdego testu. To małe okienko z przyciskami i stoperami — nie trzeba nic
zapisywać ręcznie:

1. Wpisz **Test ID** (np. `1A`), wybierz zasilanie i przeglądarkę.
2. W momencie kliknięcia **Launch** naciśnij **NOW — START STREAMU** — zapisze
   datę i godzinę z milisekundami.
3. Pięć wierszy z przyciskami **START / STOP / MARK** domyślnie: *wejście do
   świata*, *pełny ruch L→P*, *gwałtowne ruchy*, *długi płynny ruch*,
   *przejście w tło + powrót*. Nazwy można zmieniać:
   - **START → STOP** daje czas trwania (`Stoper 10.43s`),
   - **MARK** — jednoklikowy znacznik w momencie zdarzenia
     (`T+182.50s @ 20:29:04.967`) — nie trzeba liczyć skoków kursora,
   - kliknięcie w wynik pozwala wpisać czas ręcznie, gdy zapomniano STOP.
4. W polu „Notatki z gry" wpisz, co dokładnie robiłeś.
5. Po teście uzupełnij listę rozwijaną organoleptykę i naciśnij
   **ZAPISZ RAPORT**. Pliki trafią do `captures/<Test ID>_harness/`
   (`report.md` + `data.json`); ścieżka idzie do schowka — wystarczy wkleić
   ją do czatu zamiast wypełniać szablon z §2.

Harness sam zbiera:
- dane systemowe (`tools/collect_system_info.ps1`) przy zapisie,
- **CPU systemu i procesu kobuz co 2 s od momentu NOW do zapisu**
  (`tools/sample_cpu.py` → `cpu_samples.csv`, wklejane do `report.md`),
  razem z top-5 procesów, wątkami i handle'ami kobuza.

Zrzuty taskmgr i zasilania dorzucasz ręcznie do tego samego folderu.

| Test | KOBUZ_INPUT_TIMING | KOBUZ_MOUSE_FLUSH_MS | KOBUZ_THREAD_PRIORITY | Czas | Folder |
|---|---|---|---|---|---|
| 1A | 1 | nie ustawione (4 ms) | nie ustawione (priorytety ON) | 180 s | `captures/test_new_4ms_1` |
| 1B | 1 | nie ustawione (4 ms) | nie ustawione | 180 s | `captures/test_new_4ms_2` |
| 1C | 1 | nie ustawione (4 ms) | nie ustawione | 180 s | `captures/test_new_4ms_3` |
| 2A | 1 | nie ustawione (4 ms) | **0** (priorytety OFF) | 180 s | `captures/test_normal_priority_1` |
| 2B | 1 | nie ustawione (4 ms) | **0** | 180 s | `captures/test_normal_priority_2` |
| 3 | 1 | nie ustawione (4 ms) | nie ustawione | 300 s | `captures/test_focus_chrome` |

Test 3 — długa sesja: przejście w tle po 60 s i powrót.

## 1. Co robi użytkownik — identycznie w każdym teście

Agent po starcie sesji pisze: „START <ID testu>". Od tego momentu:

1. Gdy pojawi się okno kobuza — **kliknij w nie myszką** (fokus).
2. Kliknij **Launch** w launcherze GeForce NOW.
3. Poczekaj, aż gra wczyta się do menu / świata (nie przerywaj).
4. Wykonaj **pełny ruch myszą z lewej strony ekranu na prawą**, jednym
   płynnym ruchem, tak samo jak w teście A (miarka: A dawał ~6 skoków).
5. Wykonaj **3 gwałtowne ruchy** tam-i-z-powrotem (szybkie szarpnięcia).
6. Wykonaj **długi płynny ruch** po okręgu lub w poziomie (~5 s).
7. Kliknij **3 razy** lewym przyciskiem i **2 razy** przewiń kółkiem.
8. W teście 3: po 60 s przełącz się na **Chrome/Edge z animacją JS** na
   ~10 s, potem wróć do gry. W pozostałych testach zostaw okno kobuza
   na pierwszym planie.
9. Nie włączaj `Ctrl+G`, nie używaj skryptów emulujących input,
   nie odpalaj równolegle innego klienta GFN.

## 2. Co piszesz do agenta po teście — szablon (kopiuj i uzupełnij)

```
TEST: <1A|1B|1C|2A|2B|3>
START: <godzina>
KONIEC: <godzina>
RC / czas trwania: <z konsoli agenta albo kobuz.log>
WEJŚCIE DO GRY: <tak/nie, po ilu s>
OBRAZ na starcie: <czysty / rozmyty / białe pasy / czarne dziury>
OBRAZ w grze: <ostry / lekkie rozmycie / glitch'e>
DŹWIĘK: <czysty / charczy / trzaski / brak>
TIMING DŹWIĘKU: <w momencie ataku / opóźniony / nie sprawdzałem>
KURSOR — pełny ruch L→P: <liczba skoków, np. 6>
KURSOR — gwałtowne ruchy: <skacze / płynnie / czuć opóźnienie>
KURSOR — długi płynny ruch: <płynnie / schodkowo>
KLIKI i scroll: <zareagowały / nie / opóźnione>
FOKUS (test 3): <ile trwało skrypnięcie po powrocie, czy spadł bitrate/ostrość>
INNE APLIKACJE: <np. Chrome z JS, Edge, nic>
ZASILANIE: <zasilacz / bateria>
```

Agent dopisuje do tego logi (`input.log`, `video.log`, `audio.log`,
`lifecycle.log`) i zapisuje w `docs/AI_FEEDBACK.md`.

## 3. Dane, które agent wyciąga z logów

Z `kobuz_debug/input.log`:
- `queue_to_pump_us_p50/p95/p99` (i `max`, jeśli dodamy),
- `input_to_send_us_p50/p95/p99` (i `max`),
- `sctp_send_us_p95` (i `max`),
- `mouse_events`, `mouse_packets`, `queue_drops`,
- liczba zmian `focus focused=0/1`,
- czy pojawiły się wartości >33 ms.

Z `kobuz_debug/video.log`:
- `rx_kbps`, `frames_per_second`, `authenticated`, `rejected`,
- stan `focused`,
- **do dodania przez agenta**: `udp_rx_packets/s`, `udp_rx_bytes/s`,
  `sctp_tx_packets/s`, `sctp_tx_bytes/s`, `sctp_poll_us_p95`,
  `dtls_read_us_p95`, `video_receive_to_frame_us_p95`,
  `video_receive_to_present_us_p95`, `foreground_changes`,
  liczba/czas zablokowanych `send()/poll()`.

Z konsoli co 1 s: `live_input`, pakiety i odrzucenia wideo, FPS,
`underruns`, `preroll`, FPS w tle, czas skrypnięcia po powrocie.

Z systemu (użytkownik + skrypt `tools/collect_system_info.ps1`):
- zrzut ekranu `taskmgr` (zakładka Wydajność CPU),
- zrzut ustawień zasilania Windows,
- wersja Windows, sterownik Intel GPU, dokładny model CPU i liczba
  logical processors, częstotliwość CPU, temperatura/throttling,
  zasilacz/bateria, plan zasilania, `% Interrupt/DPC` (jeśli dostępne).

## 4. Kryteria sukcesu (twarde)

- `queue_to_pump p95 < 8 ms`, `p99 < 16 ms`,
- `input_to_send p95 < 8 ms`,
- `queue_drops = 0`,
- brak spadków `rx_kbps` >20–30% przy utracie fokusu,
- brak spadków prezentacji >33 ms,
- brak regresji dźwięku i obrazu.

## 5. Kolejność prac

1. Test 1A/1B/1C — domyślne (4 ms + priorytety ON).
2. Test 2A/2B — priorytety OFF (`KOBUZ_THREAD_PRIORITY=0`).
3. Test 3 — focus/Chrome 5 min.
4. Dopiero potem Test CPU/affinity (4 warianty, 5–10 min każdy).

Nie ustawiamy `TIME_CRITICAL`, `HIGH_PRIORITY_CLASS` ani
`SetAffinityMask` procesu bez wyraźnego dowodu z powyższych testów.
