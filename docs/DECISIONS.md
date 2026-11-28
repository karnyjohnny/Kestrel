# Decyzje architektoniczne „kobuza”

## Język: C++20, nie C11

Wybór: **C++20**, kompilator `g++` z `C:\Programy\w64devkit` (MinGW-w64).

Dlaczego nie C11:

- protokół ma dużo stanów (RTSP, DTLS, SCTP, kolejki, recovery). `std::optional`,
  `std::variant`, `enum class` i `constexpr` wyraźnie zmniejszają liczbę
  błędów „która to wartość / czy jest ustawiona" bez dodatkowego narzutu;
- `std::thread`, `std::atomic`, `std::chrono` dają cztery wątki i spójny czas
  bez pisania własnych owijek nad Win32;
- RAII (`unique_ptr`, `scoped_lock`, własny `Socket` z destruktorem) eliminuje
  wycieki socketów i buforów przy każdej ścieżce błędu — przy 3600 s streamu
  i restarcie sesji to kluczowe;
- `std::span<const uint8_t>` idealnie pasuje do parsowania wire bez kopiowania;
- z `-Os -fno-rtti -fno-exceptions` (tam, gdzie możliwe) rozmiar i szybkość
  są porównywalne z C; nie wprowadzamy GC ani WASM-owych warstw.

C11 wybrałbym tylko wtedy, gdybyśmy celowali w mikrokontroler. Tu mamy
Windows 10 x64 i 3,8 GiB RAM, więc standardowa biblioteka jest darmowa.

## Zasady twarde

1. **Zero gotowych stosów WebRTC.** Nie używamy libwebrtc, str0m, Janus,
   Pion, GStreamer-Webrtc itd. Wszystkie ramki i stany definiujemy sami.
2. Dozwolone są małe, jednozadaniowe biblioteki C: **mbedTLS** (DTLS 1.2,
   AES-GCM, SHA-256), **libavcodec** (dekod H.264), **libopus** (dekoder),
   **usrsctp** albo własny zminimalizowany SCTP. Nie są to stosy WebRTC;
   trzymamy je statycznie zlinkowane i pod naszą kontrolą.
3a. **Dekod i prezentacja: FFmpeg, nie własny MFT.** Decyzja zmieniona
   2026-11-26 po lekturze `KarnyNow/Dokumentacja-projektow`: lokalny build
   `ffmpeg/build_goldmont` jest zbudowany pod ten CPU, ma sprawdzone DXVA2/D3D11VA
   i zmierzone 1205 fps dekodu 720p60 oraz 118 fps całego pipeline'u
   (D3D11VA → VideoProcessorBlt → DXGI), 10 min/0 błędów. Osobny build MF
   odrzucamy jako powielanie rozwiązanej pracy. Licencja buildu: GPLv3 —
   przed dystrybucją zrobić minimalny build LGPL z samym `h264_decoder`.
3. Sygnalizacja HTTPS/WSS idzie przez **WinHTTP** (systemowy, bez OpenSSL
   i bez curl) — `WinHttpWebSocketCompleteUpgrade` daje nam RTSP-over-WS.
4. RTL obsługujemy bezpośrednio przez Win32: Winsock2 (`SO_EXCLUSIVEADDRUSE`),
   Media Foundation + D3D11 DXVA (dekod), WASAPI (audio), Raw Input (mysz/klawisze).
5. Żadnego zapisu każdego pakietu na dysk w gorącej pętli. Logi diagnostyczne
   są ograniczone licznikami i próbkami (analogicznie do `analyze.py`).
6. Kolejki z górną granicą i zdefiniowanym zachowaniem przy przepełnieniu.
   Audio nie dowodzi zdrowia wideo — osobne liczniki per etap.

## Mapa modułów (plan na całość)

```
kobuz/
  src/main.cpp                CLI, cykl życia, sygnały Windows
  src/common/                 log, clock, span/byte helpers, bounded queue
  src/session/                wczytanie handoffu, parametry z logów (config)
  src/control/                most do Python launchera (etap przejściowy),
                              RTSP/WS (WinHTTP), parser/builder SDP
  src/net/                    UDP, STUN/NATT, DTLS, SCTP
  src/media/                  SRTP, RTP/GS, AU, NACK/ACK, dekoder, Opus/RED, input
  src/ui/                     okno Win32 + swapchain D3D11
  tests/                      testy wire-formatów i parserów (bez sieci)
  reference/OpenNOW/          źródło wzorca, nie modyfikujemy
```

## Kamienie milowe

| # | Zakres | Kryterium |
|---|---|---|
| M0 | Lektura logów, analizator, OpenNOW, pomiar maszyny | `PROTOCOL_FINDINGS.md` |
| M1 | Szkielet CMake + CLI + testy wire-formatów + most do helpera | `ctest` zielone, `kobuz --selftest` |
| M2 | RTSP/WS + rezerwacja 49005/49006 + STUN | logi OPTIONS→PLAY bez gry |
| M3 | SRTP + RTP/GS + AU + dekoder DXVA + prezentacja | obraz z live sesji |
| M4 | Bundle DTLS/SCTP + RED/Opus + WASAPI | dźwięk z live sesji |
| M5 | Raw Input + HID typ 5/7/8/9/10 + SCTP | input działa w grze |
| M6 | 3600 s bez degradacji, keepalive, recovery, raport | kryterium końcowe |

## Etap przejściowy: kontrola sesji

`probe_kit/helper.bat` przyjmuje JSON na stdin i zwraca JSON na stdout.
Na początku C++ używa go do `create`/`handoff`/`release` zamiast
implementować CloudMatch od zera. Gdy M3–M5 działają, portujemy
`auth.py`/`cloudmatch.py` do `src/control/cloudmatch.cpp` na WinHTTP i
usuwamy zależność od Pythona w czasie rzeczywistym (launcher zostaje tylko
do logowania jednorazowego).

## Ryzyka

- **SCTP** — największy kawałek. Jeśli własna minimalna wersja okaże się
  za duża, używamy `usrsctp`, ale nadal pod naszymi interfejsami i z własnymi
  testami ramek; nie „wklejamy" gotowego klienta.
- **DXVA na HD 500** — trzeba zmierzyć, czy MFT H.264 720p60 startuje.
  Jeśli nie, fallback: ffmpeg `libavcodec` z `-threads 2` i niższy FPS
  negocjowany w ANNOUNCE (30), ale to ostateczność.
- **Secrets** — `token.json`, `handoff.json`, klucze SRTP zostają w
  `probe_kit/state/` i `telemetry_dump/` (gitignored). Nigdy w logach kodu.
