# TEST RESULTS — ApolloNow-NVST

Data ostatniego przebiegu: 2026-11-25

## Testy jednostkowe (offline)

`ctest --test-dir build --output-on-failure` → **7/7 PASSED**
(test_json, test_stream_config, test_diagnostics, test_stun, test_srtp_cm,
test_client, test_spsc_ring). `test_spsc_ring` wykonany 40× bez błędu.
`nvst_viewer --selftest` → **OK** (SPSC, unescape, Annex-B, Exp-Golomb).

`test_srtp_cm` sprawdza nasz AES128_CM_HMAC_SHA1_80 przeciwko wektorowi KAT
z `c11_implementation/KarnyNow/streamer/src/kn_arx_kat_vectors.h`.

## Live: wideo + audio — PASS

`nvst_probe.exe --video --duration 6 --log warn --out <dir>`:

| Etap | Status |
|---|---|
| TCP / TLS / WS upgrade | OK / 101 |
| OPTIONS / DESCRIBE / SETUP / ANNOUNCE | 200 / 200 / 200 / 200 |
| STUN/NATT ICE | 7–8/16 odpowiedzi |
| DTLS 1.2 (`use_srtp` profil 1) | OK |
| PLAY | 200 |
| Wideo: pakiety SRTP GCM | 1719/1719 odszyfrowanych |
| Wideo: AU H.264 | 73 (pierwsza keyframe) |
| Wideo: weryfikacja FFmpeg | **60/60 klatek** (1280×720 High, yuv420p) |
| Audio: pakiety SRTP-CM | 1222/1222 odszyfrowanych |
| Audio: ramki Opus zdekodowane | **1222/1222** |
| Audio: WAV | 6,11 s, 48 kHz stereo, 293 280 próbek |

Weryfikacja audio: FFmpeg czyta WAV poprawnie; `volumedetect` daje −91 dB mean —
sesja nie miała aktywnej rozgrywki, więc strumień był praktycznie ciszą.
Zgodne z adnotacją w `c11_implementation/KarnyNow/docs/BUNDLE-AUDIO.md`:
„silence ≠ bug when no game ran".

## Live — publiczny NvstClient

`nvst_probe --client --duration 10 --out <dir>`:

```
CLIENT STATS state=STOPPED video_packets=444 video_aus=15
  audio_packets=382 opus_frames=382 samples=91680
  sctp_msgs=46 dtls=1 sctp=1 input=1
```

Wszystkie etapy handshake'u (OPTIONS/DESCRIBE/SETUP/ANNOUNCE/DTLS/SCTP/PLAY)
zakończone sukcesem przez publiczny interfejs.

## A/B: GET_PARAMETER szkodzi

Test 30 min z dodatkowym wątkiem RTSP `GET_PARAMETER` co 2 s padł po 5,5 min
i logował `RTSP sequence mismatch`. Test 10 min bez tego wątku (same pingi WSS)
wytrzymał pełne 10 min. Wątek `GET_PARAMETER` wyłączony; odpowiedź na pingi
WSS została w pętli mediów.

## ✅ FINALNE PASS — gra Endfield uruchomiona przez nasz klient

Live z `scripts/preview_dx11.bat` (mpv / DX11, makro `data/login_1h.txt`
z przesuniętymi timingami o ~100 s):

- launcher GFN wystartował,
- dane logowania wpisane poprawnie (fix mapowania `@`),
- kliknięcia trafiły we właściwe miejsca,
- **gra załadowała się do świata — operator widział postać i świat**,
- stream wytrzymał pełne 10 min (`--duration 600`) bez `STREAM_STALLED`,
- zakończenie nastąpiło przez limit czasu testu, nie przez awarię.

To realizuje cel z `START_HERE.md`: prawdziwy strumień H.264 + audio
przez samodzielną bibliotekę NVST w C++20, z działającym inputem.

## PRZEŁOM: 10 min bez zatrzymania

`nvst_probe --client --duration 600` z obsługą **pingów WSS po PLAY**:
AU od 15:27:39 do 15:37:41 (pełne 600 s), **brak `STREAM_STALLED`**,
4201 AU, 12 871 pakietów wideo, 4731 pakietów audio.

Wersja bez odpowiadania na pingi WSS zawsze padała po ~5 min. To była
brakująca różnica względem OpenNOW.

## Próby utrzymania sesji (przed poprawką)

| Wersja | Czas trwania mediów | Uwagi |
|---|---|---|
| bez feedbacku (30 min test) | ~8 min | 409 AU, audio 2,36 s |
| frame-ack + QoS + keepalive + macro (12 min) | ~4,7 min | 4690 AU, audio 57 s z prawdziwym dźwiękiem (−36,9 dB) |
| + ciągły NATT (12 min) | ~4,9 min | 5413 AU, audio 58 s, `STREAM_STALLED` po ~5 min |

Wniosek: brak ciągłego NATT nie był jedyną przyczyną — sesja i tak wygasa po
~5 min. Dodano jeszcze frame-pacing i RR; test w toku.

## Uwagi

- RED w GFN: dane bloków redundantnych są **po** danych primary (nie jak w RFC 2198) —
  ustalone z rzeczywistych pakietów; `src/audio/red.cpp` to uwzględnia.
- Endpoint z RESUME bywa stary (WSS 501/502/404) — retry/świeża sesja.
- `rtcpOnSctp=0` i `=1` — oba warianty działały w testach.

## Natywny podgląd D3D11 (`nvst_viewer`) — 2026-11-24/25

Build: `cmake -S . -B build -G Ninja -DCMAKE_CXX_COMPILER=... -DAPOLLONOW_NVST_BUILD_VIEWER=ON`
→ `libapollonow_dx11_viewer.a`, `nvst_viewer.exe`, bez FFmpeg/SDL.

| Test | Wynik |
|---|---|
| Offline dekodowanie 28 przechwyconych AU (IDR + P) przez `ID3D11VideoDecoder` (`DXVA2_ModeH264_E`) | 28/28 OK, błędów DXVA brak |
| Readback NV12 zdekodowanego IDR (narzędzie diagnostyczne, nieprodukcyjne) | Y min=0 max=255 avg=114 — prawdziwy obraz |
| Offline `VideoProcessorBlt` na backbuffer BGRA8 + odczyt | B min=0 max=241 avg=119 — obraz trafia na backbuffer |
| Live 90 s @720p60 | `au=46 decoded=46 presented=46 dropped=0 resets=0`, CPU ~3%, WS 1,3 MB |
| Live 120 s @720p60 (z bootstrapem IDR) | `au=59 decoded=59 presented=59 dropped=0 resets=0`, CPU ~3%, WS 1,3 MB |

Znalezione i naprawione w toku (dzięki `../30-minute-playbook.md` z projektu równoległego):

- `Present(1,0)` blokował wątek przy utracie fokusu → białe/zamrożone okno;
  zmiana na `Present(0,0)`.
- Serwer wysyła SPS/PPS tylko przy pierwszym połączeniu do seatu → drugi klient
  dostawał same slice'y (`decoded=0`). Dodany zapis i powtarzanie IDR co 30 AU.
- Błąd parsowania RBSP razem z bajtem nagłówka NAL → fałszywy `pps_id`
  („brak PPS dla slice"); poprawka `data()+1`.
- DPB zapisywał każdą referencję do `dpb[0]` → zniekształcone P-ramki;
  poprawka na pierwszy wolny slot.

**Pozostaje otwarte:** operator zgłasza artefacts/zniekształcenia obrazu mimo
pełnego `decoded==presented`. Playbook (§7.2) przypisuje miękkie krawędzie i
artefakty adaptacji bitrate'u po stronie serwera, nie dekoderowi. Wymagany jest
jeszcze czysty test 600 s z pierwszym połączeniem do świeżego seatu.
