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

## Twarde zasady
- Nie cofaj commitów ani nie wprowadzaj poprawek „na ślepo" — użytkownik
  wyraźnie powiedział: nie naprawiać do zrzutów.
- Nie publikuj tajemnic: `tools/clauncher/state/`, `kobuz_debug/`, `captures/`
  są gitignored.
- Każda przyszła zmiana: jeden commit + wpis w `docs/AI_CHANGES.md`
  z dowodem i tym, czy była weryfikowana live.
