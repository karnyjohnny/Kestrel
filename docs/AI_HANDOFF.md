# Zlecenie dla modelu w codespace (branch `ai-review`)

## Stan projektu (nie cofaj tego!)
Fundament działa i jest zweryfikowany live:
- Wideo: `kobuz --play`, D3D11VA zero-copy, 56 391/56 391 pakietów SRTP,
  0 odrzuconych w 180 s, obraz organoleptycznie idealny po rozgrzaniu.
- Audio: DTLS-SRTP 0x0001 → 60 B KMI → server half → AES-CM/HMAC-SHA1,
  RED/Opus → WASAPI. 36 160/36 160 uwierzytelnionych, 36 158 zdekodowanych,
  `decerr=0`, 0 crashy w 180 s. Dźwięk menu i klikania słyszalny, timing OK.
- Input: Raw Input 8 ms, F13 w overlayzie, brak crashy przy Alt+Tab.

**Nie zmieniaj** PRF/KDF/IV/KMI/SRTP bez `--selftest` i `--audio-probe`
(zobacz `docs/PROTOCOL_FINDINGS.md` — tam są dowody i błędy, które już
naprawiliśmy). `ctest --test-dir build --output-on-failure` musi być zielone.

## Zadanie główne: glitch'e na starcie strumienia
Objaw użytkownika: pierwsze sekundy obrazu mają artefakty/rozmycie, potem
obraz jest idealny i pozostaje taki przez minutę. Brzmi jak problem zimnego
startu dekodera/renderera (pierwsze AU, SRV, swapchain, synchronizacja),
nie z samym kodekiem.

Zrób:
1. Przeczytaj `src/media/d3d11_player.cpp`, `src/media/h264_decoder.cpp`,
   `src/media/video_rx.cpp` i `docs/RENDER_BENCHMARK.md`.
2. Wyjaśnij, co może powodować glitch'e tylko na starcie — z kodu i logów,
   nie przez zgadywanie. Jeśli potrzebujesz dowodu, zaproponuj konkretny
   pomiar/log do dodania (nie włączaj go domyślnie na produkcję).
3. Zaproponuj i zaimplementuj **jedną**, najlepiej uzasadnioną poprawkę.
   Dodaj test albo krótki `docs/AI_CHANGES.md` z dowodem.

## Zadanie poboczne 1: pre-roll audio 60–80 ms
Obecnie pre-roll rośnie 85 → 200 ms w 3 minuty, underruny ~64/3 min.
Cel: 60–80 ms i <10/min. Wzorzec: `artifacts/legacy/src/kn_audio.c`
(`kn_audio_feed_plan`, SPSC ring) i `docs/PROTOCOL_FINDINGS.md` §10p.
Zmień tylko buforowanie w `src/media/audio_player.cpp`. Nie ruszaj SRTP.

## Zadanie poboczne 2: przygotowanie do 3600 s
Przejrzyj `tools/run_session.ps1`, `tools/clauncher/main.py` i `src/main.cpp`
pod kątem: odświeżanie tokenu, RESUME po martwym seacie, brak wycieków
pamięci w 1 h, liczniki diagnostyczne. Zaproponuj (nie musisz implementować)
plan testu godzinnego i listę ryzyk.

## Zasady
- Jedna zmiana = jeden commit = krótki wpis w `docs/AI_CHANGES.md`.
- Bez tajemnic: `tools/clauncher/state/`, `kobuz_debug/`, `captures/` są
  gitignored. Nie wklejaj tokenu ani zrzutów KMI do repo.
- Nie masz żywego tokenu GFN; jeśli czegoś nie możesz zweryfikować, napisz
  „niezweryfikowane" zamiast udawać sukces.
- Nie instaluj nowych zależności, nie zmieniaj architektury.
- Pracuj na `ai-review`, nie na `main`.

## Pliki wejściowe
- `docs/PROTOCOL_FINDINGS.md`, `docs/PROGRESS.md`, `docs/RENDER_BENCHMARK.md`
- `artifacts/legacy/` — wybiórcze, działające źródła C11 z KarnyNow/Apollo
  (DTLS exporter, SRTP CM, RED/Opus, WASAPI), bez tajemnic.
- `docs/ai_evidence/CRASH_TRACE.md` — historyczny crash (już naprawiony),
  zostawiony jako przykład drogi dochodzenia.

Kryterium: `--selftest`, `ctest` zielone; `--audio-probe` daje `ok=8/8`;
`docs/AI_CHANGES.md` zawiera uzasadnienia i sugestię dalszego testu live.
