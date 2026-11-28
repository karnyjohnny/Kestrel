# Gotowe komendy do testów po powrocie do laptopa

Wszystkie zakładają branch `ai-review`, katalog `C:\Users\Laptop\Desktop\Kestrel`
i czyste środowisko (żadnych zmiennych `KOBUZ_*`, `OPENNOW_NVST_TRACE`).

## 0. Przygotowanie (offline)
```powershell
git pull
cmake --build build
.\build\src\kobuz.exe --selftest
ctest --test-dir build --output-on-failure
```
Oczekiwane: `selftest: OK`, `100% tests passed`, `git status --short` puste.

## 1. Test A2 — input w kobuzie (poprawka po teście A)
```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tools\run_session.ps1 `
  -Client kobuz -Seconds 180 -OutDir captures\test_A2 -Play -MaxAttempts 12
```
Kroki: kliknij w okno kobuza (fokus), Launch, wejdź do świata gry, przesuń
kursor z lewej strony ekranu na prawą tak samo jak w teście A.
Zapisz: liczbę skoków kursora (A było ~6), `live_input` z logu co 1 s,
czy był glitch na starcie i czy dźwięk pozostał czysty.

## 1B. Test priorytetów i 4 ms flush (nowa zmiana)
Uruchom dwa identyczne kroki po 180 s:

```powershell
$env:KOBUZ_INPUT_TIMING="1"
powershell -NoProfile -ExecutionPolicy Bypass -File tools\run_session.ps1 `
  -Client kobuz -Seconds 180 -OutDir captures\test_priority_4ms -Play -MaxAttempts 12
Remove-Item Env:KOBUZ_THREAD_PRIORITY
Remove-Item Env:KOBUZ_INPUT_TIMING
```

W drugim przebiegu ustaw `$env:KOBUZ_THREAD_PRIORITY="0"` i zachowaj
`KOBUZ_INPUT_TIMING=1`, porównaj `kobuz_debug/input.log`:
- p95/p99/max `queue_to_pump_us`,
- p95/p99/max `input_to_send_us`,
- `mouse_packets/s`, `queue_drops`,
- czy 6 skoków kursora zanika,
- czy p95 FPS/prezentacji i jitter obrazu nie pogorszyly się.

Nie ustawiaj `TIME_CRITICAL` ani procesu na `HIGH_PRIORITY_CLASS`.

## 2. Test B2 — referencyjny input natywnego GFN
```powershell
# Uruchom GeForce NOW normalnie (bez naszego automatu).
```
Porównaj z A2:zero delay, brak teleportu, ostrość w tle.

## 3. Test focus/background — priorytet wątków
W trakcie dowolnej sesji (A2 albo B):
1. wejdź do gry i zacznij nagrywać dźwięk,
2. przełącz się na przeglądarkę wykonującą JS na ~10 s,
3. wróć do gry.
Zapisz: czy dźwięk przycinał się, czy bitrate/ostrość spadły, ile trwało
„skrypnięcie". Wzorzec z testu C: natywny GFN trzyma ostrość w tle.

## 4. Test długi (soak) — dopiero po A2 i focusie
```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tools\run_session.ps1 `
  -Client kobuz -Seconds 3600 -OutDir captures\soak_3600 -Play -MaxAttempts 14
```
W trakcie: obserwować `live_input`, `audio rtp`, `underruns`, `preroll`,
zużycie pamięci i ewentualne `close_notify`/RESUME. Token odświeża automat
przed nowym seatem; w trakcie jednej sesji klient go nie odświeża.

## Kryteria zapisu wyniku
Do `docs/AI_FEEDBACK.md` dopisz: numer testu, `rc`, liczbę pakietów,
`live_input`, organoleptykę (obraz/dźwięk/input) i ewentualne zrzuty
do `tests/screenshots/`.
