# Wiadomość dla drugiego agenta (branch `ai-review`)

Cześć — mamy komplet powtarzalnych danych z live. **Nie zmieniaj jeszcze kodu
"na ślepo"**: poniżej jest konkret, gdzie co leży i co mierzyć.

## Gdzie są dane

- `docs/AI_FEEDBACK.md` — pełna historia testów A/B/C, A2 i Podsumowanie 1A/1B.
- `docs/LIVE_TEST_PROTOCOL.md` — ustandaryzowany protokół, kryteria sukcesu,
  instrukcja obsługi harnessu (przycisk **MARK** daje `T+x.xxs @ hh:mm:ss.mmm`).
- `docs/AI_CHANGES.md` — Twoje poprzednie zmiany i ich uzasadnienie.
- `tools/analyze_test.py` — analiza logów; uruchom:
  `python tools\analyze_test.py captures\test_new_4ms_2`
- `tools/live_harness.py`, `tools/sample_cpu.py` — narzędzia pomiarowe
  (harness DPI-aware, CPU co 2 s przez `GetProcessTimes`).
- Wyniki live (gitignored):
  - `captures/test_new_4ms_1/analysis.md` (1A, 180 s, rc=0),
  - `captures/test_new_4ms_1b/analysis.md` (powtórka, ~323 s, przerwany),
  - `captures/test_new_4ms_2/analysis.md` (1B, ~364 s, przerwany),
  - `captures/1A_harness/report.md`, `captures/1B_harness/report.md`
    (stopery/znaczniki, organoleptyka, notatki, dziennik zdarzeń),
  - `kobuz_debug/{input,video,audio,lifecycle}.log` (ostatni bieg).

Wszystkie biegi z `KOBUZ_INPUT_TIMING=1`, domyślnym flushem **4 ms** i
priorytetami **ON** (`receive_thread_priority=above_normal` w `lifecycle.log`).

## Co wynika z pomiarów

1. **Priorytety + 4 ms nie pomogły.** W liniach z ruchem myszy mediana
   `queue_to_pump p50` ≈ 17,6 ms, max ≈ 22,7 ms (wymaganie: p95 < 8 ms,
   p99 < 16 ms). Trzy biegi dają praktycznie identyczny wynik.
2. SCTP odpowiada w 200–378 µs (p95), `queue_drops=0` → nie jest wąskim
   gardłem. Wąskie gardło jest **przed/podczas samego sendu**.
3. Jest jeden powtarzalny outlier: `input_to_send=263 744 µs` przy
   `queue_to_pump p50=51 µs`. Czyli zdarzenie zostało szybko wzięte z kolejki,
   ale worker utknął zanim wywołał `sctp_->send()`. To najciekawszy trop —
   sprawdź, co dokładnie mierzy `input_to_send` i czy w tym miejscu nie ma
   blokującego `send()` / mutexu / oczekiwania na wątek główny.
4. Obraz, dźwięk i SRTP bez regresji: 0 odrzuconych pakietów wideo,
   `SRTP bad=0`, `decerr=0`, FPS ~58, `rx_kbps` 4,3–4,8 Mb/s.
5. Zmiany fokusu w logach (8/24/46) to w dużej mierze klikanie w harness
   przez użytkownika. Nie traktuj jako regresji, ale **odfiltruj je** przy
   ocenie wpływu `WM_KILLFOCUS`.
6. Dane CPU z raportu 1B są nieważne (stary próbnik nie widział procesów).
   Błąd jest już naprawiony w `tools/sample_cpu.py`; następny bieg da poprawne
   CPU systemu, CPU kobuza, wątki, handele i top-5 procesów.

## Czego oczekujemy teraz

- Zaproponuj jedną, mierzalną zmianę w torze
  `WM_INPUT → kolejka → InputPump → sctp_->send()`, która zbije
  `queue_to_pump p50` poniżej ~8 ms. Nie dotykaj audio, wideo ani SRTP.
- Jeśli uważasz, że wątek główny blokuje pumpę — zaproponuj konkretne
  odseparowanie (osobny wątek inputu z własnym priorytetem, bez współdzielenia
  mutexu z renderem), a nie podnoszenie priorytetów wszystkich wątków.
- Dodaj brakujące liczniki z poprzedniego zlecenia: `udp_rx_packets/s`,
  `udp_rx_bytes/s`, `sctp_tx_packets/s`, `sctp_tx_bytes/s`,
  `sctp_poll_us_p95`, `dtls_read_us_p95`, `video_receive_to_frame_us_p95`,
  `video_receive_to_present_us_p95`, `foreground_changes`, czasy zablokowanych
  `send()/poll()`.
- Po zmianie: `cmake --build build`, `kobuz --selftest`,
  `ctest --test-dir build --output-on-failure`, wpis do `docs/AI_CHANGES.md`
  z dowodem i informacją, czy zmiana była weryfikowana live.
- Wariant `KOBUZ_THREAD_PRIORITY=0` nadal nie jest zmierzony. Jeśli chcesz
  go porównać, zrób to jako osobny test, nie razem z innymi zmianami.

Wszystko jest na `origin/ai-review` (ostatni commit z danymi: ten wpis).
Nie cofaj commitów użytkownika i nie publikuj tajemnic (`tools/clauncher/state/`,
`kobuz_debug/`, `captures/` są gitignored).
