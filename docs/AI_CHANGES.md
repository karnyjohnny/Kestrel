# Zmiany AI

## 2026-11-28 — pierwszy prezent D3D11

**Problem:** `open()` budował swapchain, urządzenie, shadery i widoki,
ale pierwszy przekaz obrazu był jednocześnie pierwszym `Present()`.
`make_views()` i pipeline Y/UV także uruchamiały się dopiero przy pierwszej
dekodowanej klatce. Dla 1280×720@60 fps pierwszy okres może obejmować
rozgrzewanie DXGI/D3D11.

**Zmiana:** przed rozpoczęciem strumienia `make_renderer()` czyszczy
backbuffer i wykonuje jeden wczesny prezent z `Present(0,0)`, a następnie
`Flush()`. Sposób nie zmienia dekodowania, SRTP ani układu H.264.

**Dowód kodu:** benchmark potwierdził, że D3D11VA ma 60 ms `first frame`
i zerowy copy; w produkcyjnym `D3D11Player::open()` nie było jeszcze
prezentacji przed strumieniem. Komentarz i pomiar są opisane w
`docs/RENDER_BENCHMARK.md`.

**Dalszy test live:** uruchomić `kobuz --play` 5× z nowym seatem i zarejestrować
czy artefakty przez pierwsze 1–3 s znikają. Zalecany pomiar:
`QPC` dla `open()`, pierwszego `push()`, pierwszego `Present()` i pierwszego
widocznego obrazu; logować tylko opcjonalnie w czasie diagnostyki.
Niezweryfikowane, bez żywego seatu: korzystność tej poprawki na rzeczywistym
kodzie live jeszcze nie jest potwierdzona.

## 2026-11-28 — zakres adaptacyjnego pre-roll audio

**Problem:** `preroll_ms` startował od 80 ms, ale przy każdym underrunie
rosło o 5 ms aż do 200 ms, co odpowiada obserwacji 85 → 200 ms i
~64 underrunów/3 min.

**Zmiana:** pre-roll jest ograniczony do zakresu 60–80 ms. Po 20 s bez
adaptacji może zejść o 5 ms do 60 ms; underrun podnosi go o 5 ms, ale
tylko do 80 ms. Nie ruszono SRTP ani dekodowania Opus.

**Dowód:** stałe i ścieżka w `src/media/audio_player.cpp` są zgodne ze
wzorcem opisanym w `docs/PROTOCOL_FINDINGS.md` §10: start 80 ms,
floor 60 ms, krok 5 ms, stabilizacja 20 s.

**Dalszy test live:** sesja 180 s z logiem co 1 s; ocenić czy
`preroll_ms` pozostaje 60–80 i `underruns` jest <10/min.
Niezweryfikowane bez live tokena.

## 2026-11-28 — plan testu 3600 s i ryzyka

**Token i seat:** `tools/run_session.ps1` odświeża token przed nowym seatem,
ma ograniczony reuse 120 s i próbuje `create`/`RESUME` do 4 razy.
`tools/clauncher/main.py` zapisuje `session_id` natychmiast i wykrywa
martwy seat (`errorCode=1` oraz brak `connectionInfo`) zamiast czekać
na kolejkę. To jest istniejąca baza dla 3600 s; klient sam nie musi
wykonywać odświeżania w pętli sesji.

**Proponowany test:** 1) 60 s smoke z nowym seatem i pełnymi telemetry
logami; 2) 15 min z kontrolą FPS, pakietów SRTP, underrunów, pamięci
i handoff/transport; 3) 3600 s z takim samym buildem i jednym seatem.
Co 60 s zapisać PID, WorkingSet/PrivateBytes, licznik klatek wideo,
pakietów audio, underruny, pre-roll, błędy dekodera i `GetForegroundWindow`.

**Ryzyka:** Zmienność dostępności/reuse seatu, wygaśnięcie tokenu albo
handoffu, FEC/NACK i skoki `frame_index`, utrata focusu/Alt+Tab,
rosnący PMM/heap w PCM/FFmpeg/WASAPI, `D3D11` zwalnianie ramek albo
nieoczekiwane zamknięcie SCTP/RTSP. Niezweryfikowane bez 3600 s live;
nie dodano testu automatycznego ani zmiany refreshu w czasie sesji.
