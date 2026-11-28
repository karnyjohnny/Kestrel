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
