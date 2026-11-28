# Zlecenie dla modelu w codespace (branch `ai-review`)

## Cel
Doprowadzić kobuz (natwny klient C++20 GeForce NOW, N3350) do stanu:
1. stabilny stream 1 godzinę bez crashy,
2. obraz bez narastających artefaktów (obecnie jakość pogarsza się z czasem),
3. dźwięk Opus/WASAPI bez „strzelania" i z pre-roll ~60–80 ms,
4. input bez skoków kursora i bez crashy przy Alt+Tab,
5. dokumentacja każdej zmiany.

## Najważniejsze ograniczenia
- **Nie masz tokenu GFN ani seatu** — nie możesz przetestować na żywo. Nie zgaduj:
  każda zmiana protokołu/szyfrów musi mieć golden test albo dowód z logu/wektora RFC.
- **Nie zmieniaj kluczy, PRF, IV ani KDF bez uruchomienia `--selftest` i
  `--audio-probe`.** Przeszłe błędy dokładnie w tych miejscach kosztowały godziny.
- W repo nie ma tajemnic: `tools/clauncher/state/`, `kobuz_debug/`, `captures/`
  są gitignored. Nie dodawaj logów z tokenem ani zrzutów KMI.
- Pracuj na branchu `ai-review`. Nie commituj na `main`.
- Nie instaluj nowych zależności ani nie zmieniaj architektury „bo wygodniej".

## Stan na przekazanie (fakty z logów)
- Wideo: SRTP wideo działa, 0 odrzuconych pakietów w 60–120 s sesjach.
- Audio: **SRTP audio działa** — 12 126/12 126 uwierzytelnionych, 0 bad.
  RED/Opus dekoduje się (`decoded≈opus`, `decerr=0`), WASAPI startuje.
  Pre-roll rośnie 85 → 135 ms w 60 s, underruns ~10–12/min (za dużo).
- Crash: powtarzalny `0xC0000005` w `msvcrt.dll+0x744c9` (`memcpy`) po
  15–50 s. Stack trace w `docs/ai_evidence/CRASH_TRACE.md`.
- Obraz: z czasem narastają artefakty/rozmycie; benchmark
  `tests/n3350_h264_bench` pokazuje D3D11VA 0,392 ms CPU/klatkę.
- Input: F13 (VK 0x7C) co 60 s tylko w overlayzie; Raw Input z koalescencją
  8 ms; przy zmianie fokusu zerujemy zaległą deltę.

## Pliki, od których zacznij
- `docs/PROTOCOL_FINDINGS.md` — cała wiedza o NVST, z błędami i ich dowodami.
- `docs/PROGRESS.md`, `docs/RENDER_BENCHMARK.md`.
- `src/media/audio_player.cpp` — WASAPI + Opus + kolejka PCM (miejsce crashu).
- `src/media/audio_rx.cpp`, `src/media/audio_srtp.cpp` — demux i SRTP audio.
- `src/net/dtls_client.cpp` — eksporter RFC 5705 (master z callbacku mbedTLS).
- `src/media/d3d11_player.cpp` — renderer D3D11VA (artefakty obrazu).
- `artifacts/legacy/` — wybiórcze, działające źródła C11 z KarnyNow/Apollo:
  `kn_dtls.c` (eksporter), `knsrtp.c` (AES-CM/HMAC), `kn_arx.c` (RED/Opus),
  `kn_audio.c` (WASAPI) i dokumentacja `BUNDLE-AUDIO.md`, `TEST_RESULTS.md`,
  `KNOWN_ISSUES.md`. To wzorzec, nie kod do wklejenia.

## Kolejność pracy (jedna zmiana naraz, commit po każdej)
1. **Crash w `memcpy`** — zlokalizuj z adresów w `CRASH_TRACE.md`; dodaj test
   albo log potwierdzający poprawkę.
2. **Jakość dźwięku** — pre-roll 60–80 ms, brak „strzelania"; porównaj z
   `kn_audio.c` (WASAPI feed plan, SPSC ring, format mix).
3. **Artefakty obrazu** — porównaj `d3d11_player.cpp` z benchmarkiem i
   dokumentacją; znajdź przyczynę narastania, nie maskuj filtrem.
4. **Dokumentacja** — `docs/AI_CHANGES.md`: co zmieniłeś, dlaczego, dowód,
   ryzyka i sugestie dalszych prac.

## Kryteria akceptacji
- `cmake --build build`, `ctest --test-dir build --output-on-failure`,
  `kobuz --selftest` zielone.
- `--audio-probe` na dołączonym zrzucie daje `ok=8/8` dla profilu 0x0001.
- Brak crasha w 60 s sesji (jeśli nie możesz uruchomić — uzasadnij statycznie).

Nie publikuj tajemnic. Nie zmieniaj `main` bez zgody.
