# Co wiemy o sesji — ustalenia z logów i z maszyny

Dokument pisany po lekturze `LOGS_GUIDE.md`, uruchomieniu analizatora i
przeczytaniu `ANALYSIS.md`, `probe_kit/README.md` oraz dokumentacji OpenNOW
sklonowanego do `reference/OpenNOW`. Wszystkie liczby poniżej mają wskazane
źródło. Sekrety (tokeny, klucze SRTP, Ice credentials) zostawiamy w logach —
nie kopiujemy ich do repozytorium.

## 1. Maszyna (pomiar z Win32/CIM, 2026-11-26)

| Element | Wynik |
|---|---|
| CPU | Intel Celeron N3350 @ 1,10 GHz, **2 rdzenie / 2 wątki**, L2 1 MB, L3 24 KB (wg CIM) |
| RAM | 4 112 703 488 B ≈ **3,83 GiB** |
| GPU | Intel HD Graphics 500 (Gen9), sterownik 31.0.101.2115 |
| Ekran | 1920×1080 @ 60 Hz |
| OS | Windows 10 IoT Enterprise LTSC 19045, 64-bit |
| Toolchain | `C:\Programy\w64devkit`: g++/gcc (MinGW-w64), CMake, Ninja, Make; ponadto cargo/rustc, Python 3.12, ffmpeg.exe |
| Brak | MSVC, clang, vcpkg, gotowych nagłówków OpenSSL/libopus/usrsctp w w64devkit |

Wniosek: dekodowanie 1280×720@60 H.264 na samym CPU N3350 będzie ryzykowne;
celujemy w DXVA/Media Foundation na HD 500. Wszystkie-hot-pathy muszą być
jednowątkowo lekkie i bez alokacji.

## 2. Profil sesji (źródło: `09_nvst_handoff.json`, `07_crypto_and_handshakes.log`,
   `03_webrtc_sdp_ice.log` — ANNOUNCE)

| Parametr | Wartość | Uwagi |
|---|---|---|
| Gra | Arknights: Endfield, `app_id=107057914` | domyślna gra launchera |
| Czas trwania | 1800 s (probe), logi obejmują 1807,5 s | `01`, ANALYSIS.md |
| Profil wideo | H.264, **1280×720 @ 60 fps**, 8-bit 4:2:0 | `negotiatedStreamProfile` |
| Maks. bitrate | 8,0 Mb/s (`initialBitrateKbps=8000`, `initialPeakBitrateKbps=8000`) | ANNOUNCE |
| H.264 profile/level | max profile 3, level 51 | ANNOUNCE `maxH264Profile/Level` |
| packetSize | 1280 B (serwer oferował 1408) | ANNOUNCE |
| NACK | włączony (`enableRtpNack:1`) | ANNOUNCE |
| FEC | `fec_percentage=15` (obserwowane w GS extension) | `05` |
| Kolejka RTP | 1024 pakiety / 8 ms / 68 ms wait | DESCRIBE `a=x-nv-general.rtpQueue*` |
| Frame pacing | tryb 2 po stronie klienta, serwer oferował 0; PID target 16666 µs | DESCRIBE + ANNOUNCE |
| SRTP | `AEAD_AES_256_GCM_8`, key_id 2155800489 | `07`, `09`; surowy klucz tylko w logach |
| Audio | Opus, PT 111 (RED 63), 48 kHz, 2 kanały, SSRC 1, `mid=0` | `09`, `04` (hex `80 3f ...`, SSRC `00000001`) |
| Mic | `rtcMicOnNativeBundle:1`, `micSsrcConfig.senderSsrc:1` | ANNOUNCE |
| DTLS | fingerprint SHA-256 (zdalny 95 B), `setup:actpass` | `07`, ANNOUNCE |
| ICE | ufrag/pwd w `09` i ANNOUNCE; `ice-options:trickle`; STUN/NATT v6 | `07`, `09` |
| Wewnętrzne porty | video/mjolnir **49005**, bundle **49006** | `01`, `09` |
| Peer | 185.136.70.135:5004–5005 (video i bundle), RTSPS wss://…:322 | `01`, `09`, `03` |
| Lokalny IP | 192.168.100.5 (candidate w ANNOUNCE) | `03` |
| Reorder | 1024 pakiety, `max_access_unit_bytes=2097152`, timeout 8 s, startup 60 s | `07` |
| QoS | `qosTimings_v5`, `qosFeedbackVersion=7`, `qosBlobStatsVersion=9`, max control report 1071 B | `09`, `07` |
| Recovery | `refPicInvalidation=true`, `enableRecoveryMode=true`, próg 6000 ms, 4 nieprawidłowe referencje | `09` |
| HID | `hid_device_mask=4` | `07`, `09` |

## 3. Cykl życia (źródło: `01_lifecycle_and_state_machine.log`, `03`)

```
t=0,000s  probe_start (--attach --game 107057914 --seconds 1800)
t=0,008s  selected_game
t=0,053s  endpoint resolved (RTSPS :322), kandydat :48322
t=0,154s  sockets_reserved bundle=:49006 mjolnir=:49005
t=2,443s  WS OPTIONS  -> 200 (X-GS-Version 14.2)
t=2,479s  WS DESCRIBE -> 200 + RAW_SDP (~4,3 tys. linii)
t=2,729s  WS SETUP streamid=video/0/0 -> 200; Transport: X-GS-ServerPort=5004-5005
t=2,876s  ANNOUNCE_SDP_BEGIN/END, negotiation OK (1 próba)
t=3,295s  WS ANNOUNCE -> 200
t=4,149s  pierwsze pakiety STUN na bundle
t=4,155s  WS PLAY wysłane; odpowiedź 200 dopiero o t=5,575 s (po DTLS/SCTP)
t=5,635s  TransportReady(dtls), TransportReady(sctp), InputReady(3)
t=4,981s  pierwsze Opus; t=5,612 s pierwsze RTP wideo
t=7,162s  focus_change active=true, pierwsze wejście TX
t=1806,995s session_summary
t=1807,485s seat_released; graceful_shutdown
```

`TransportReady` przed `PLAY` — zgodne z `docs/streamer-comparison/rtsp-negotiation.md`
w OpenNOW. Kolejność: **zarezerwuj socket → OPTIONS/DESCRIBE/SETUP/ANNOUNCE →
DTLS/SCTP → PLAY → aktywacja inputu**.

## 4. Warstwa wideo (`04`, `05`, `10`)

- UDP datagram na mjolnir: `wire_bytes=1304`, `payload_offset=32`,
  `plaintext_bytes=1264`. RTP: `pt=102`, `seq`, `rtp_ts` (zegar 90 kHz),
  `ssrc=0x807ee7a9`.
- Pierwszy pakiet access unit zawiera w sobie SPS/PPS/IDR:
  `00 00 00 01 67 64 00 32 … 00 00 00 01 68 … 00 00 00 01 65 …`.
  Kolejne ramki zaczynają się od NAL `61` (non-IDR).
- Rozszerzenie GS `0x4753`, 16 B, np.
  `000000000100000005002000f0004003`: `stream_packet_index=0`,
  `frame_index=1`, `flags=0x05` (SOF=1, pic=1), `fec_percentage=15`,
  `fec_source_packets=13`. Flagi: SOF/EOF/PIF. To źródło granic access unit,
  numeru ramki i współrzędnych FEC.
- `frame_ack,frame=N bytes=M` — potwierdzenie złożonej ramki
  (np. `frame=4 bytes=12592`). Łącznie 101 795 ACK-ów.
- `nack_request` — 151; `keyframe_request` — 2; wykryte IDR — 2
  (tyle samo co flag keyframe z transportu).
- Zdrowie (ANALYSIS.md): 1 090 045 pakietów po SRTP, **0 błędów SRTP**,
  1 968 524 rozszerzeń GS, 334 luki w numerach ACK (maks. 405), 50 luk >10,
  11 >100. Mimo to probe zgłasza `decoded=101734 presented=101734`,
  `skipped=0` — czyli luki w ACK to nie jest utracona klatka, raczej
  Temporal/frame-index skoki lub zachowanie sondy; do wyjaśnienia w fazie testów.
- UDP timing: mjolnir mediana dt=70 µs, p95=13,8 ms, max=6,08 s;
  bundle mediana 1423 µs, p95=11,4 ms, max=6,10 s (przerwy na focus change).
- Format NACK-v2 (z `reference/OpenNOW/docs/mjolnir-nack-v2.md`, do weryfikacji
  na live): ServerControl `0x0317`, payload `u8 ver=2, u8 stream=0, u8 count`,
  potem rekordy `u16LE base` + `u64LE bitmap` (3+10·N B).

## 5. Dźwięk (`11`, `04`, `09`, OpenNOW `docs/streamer-comparison/audio.md`)

- RTP na bundle: `80 3f <seq> <ts> 00 00 00 01` → PT **63 = RED**, SSRC **1**.
- Po RED: `opus_after_red rtp_ts=… bytes=…` — typowo ~50 B na 10 ms
  (960 próbek przy 48 kHz). `rtp_ts` rośnie o 240 na pakiet.
- Kolejka audio: 343 753 pakiety, 358 odrzuceń. To <0,11% — akceptowalne.
- OpenNOW: bufor sieci 45–200 ms, RED PT 63, Opus PT 111, 8 bloków
  redundancji max; WASAPI/SDL 48 kHz stereo.

## 6. Wejście (`06`, `13`, OpenNOW `docs/streamer-comparison/mouse-input.md`)

- Pakiet HID typu 7 (relatywny), 22 B:
  `07 00 00 <dx BE i16> <dy BE i16> 00…00 <timestamp>`.
  Przykład: `0700000000000003000000000000000661321cb87b5b` → dx=0, dy=3.
- `sender_ts_us` w logu to czas nadania (µs epoki), nie pole wire.
- `TX_ENCAPSULATED route=captured_input_packet` — 225 829 pakietów,
  tyle samo co surowych (brak zagubień po enkapsulacji).
- `InputReady(3)` w `13`; `CursorCapture(true/false)`, komunikaty `Cursor([...])`.
- Kanał: PR-SCTP, SID 6, unordered, 300 ms lifetime (według OpenNOW);
  przyciski/wheel — reliable control; motion — typ 7.
- Typy HID: 5 absolute (26 B), 7 relative (22 B), 8/9 button (18 B),
  10 wheel (22 B). NVST wrap: `COMMAND_REMOTE_INPUT=0x0206`.
- Feature type 10 (mouse accel/speed) wysyłany przy fokusie — do odtworzenia.

## 7. Transport / niezależne legi

- **Mjolnir**: surowy SRTP na UDP 49005 → 5004/5005. Nie wymaga DTLS —
  klucz z SDP `encryptionKey`.
- **Bundle**: UDP 49006 → 5004, STUN/NATT, DTLS 1.2, SCTP, RTP audio (PT 63/111),
  RTCP, input. To jedyny kanał dla wejścia i dźwięku.
- RTSP idzie przez WebSocket (`wss://…:322/rtsp`), nie bezpośrednio TCP.
- Keepalive: `GET_PARAMETER` co 2 s (według OpenNOW), `551` też OK.

## 8. Czego w logach NIE ma (do zmierzenia / wyciągnięcia z kodu OpenNOW)

1. Dokładny layout bitów GS extension (sonda loguje już sparsowane pola,
   ale `fec_percentage=15` nie daje się wprost odczytać z hex — trzeba
   zestawić z kodem `nvst.rs` i potwierdzić na żywym strumieniu).
2. Kompletny format DTLS ClientHello/ServerHello i kem/ciphersuite — logi
   mają tylko fingerprinty. Do przechwycenia własnym snifferem przy pierwszym
   uruchomieniu nowego klienta.
3. Ramki SCTP (chunk type/flags/stream id/PPID) — logi mają tylko
   zenkapsulowane dane wejściowe. Źródło: `nvst_input.rs` i str0m w OpenNOW.
4. Format `frame_ack` na wire (czy SCTP control, czy inna wiadomość).
5. Wartość `mouse accel/speed` (OpenNOW wysyła 0/10 przy fokusie).
6. Dokładny rozkład 334 luk w `frame_ack` — sprawdzić korelację z
   `focus_change` i `Dropped(MediaConsumerBackpressured)` w `13`.

## 9. Wnioski dla projektu

- Dwa legi transportu muszą być osobnymi wątkami; audio nie dowodzi, że
  wideo jest zdrowe (zgodnie z AGENTS.md w OpenNOW).
- Sondy nie mogą być trybem docelowym: nie logujemy każdego pakietu na dysk.
- Kolejki ograniczone: wideo 2 access units, audio 45–200 ms + ~120 ms PCM,
  input 256 komunikatów / 64 KiB.
- Pierwszy cel: video + audio + input przez 3600 s na N3350 bez wzrostu
  pamięci i bez zatrzymania strumienia przy focus-change.

## 10. Bramka PLAY — wyniki pomiarów na żywo (2026-11-27)

Próby na świeżych seatach (każda z nowym `create`+RESUME, endpoint `:322`):

| Konfiguracja klienta | Wynik PLAY | Wniosek |
|---|---|---|
| Sygnalizacja bez STUN/DTLS | **455** | „Method Not Valid in This State", pusty body |
| + DTLS 1.2 z prawdziwym certem ECDSA P-256 (fingerprint z ANNOUNCE) | **400** | bramka przesunięta: rig ocenia żądanie, ale odmawia |
| + pump STUN 20 ms + `use_srtp` 0x0001 + SCTP 8 kanałów | DTLS bywa timeout, zależnie od riga | zmienność seatów; wymagany pomiar packet-level |

Dokładna recepta z `KarnyNow/Dokumentacja-projektow/ApolloNow/20-HANDOFF.md`
i `KarnyNow/c11_implementation/docs/{DTLS,SCTP}.md` (run 16, pierwszy PLAY 200):

1. STUN USERNAME = `iceUserNameFragmentV2 + serverBundlePort + ":" + lokalny_ufrag`
   (13 znaków po stronie zdalnej) — bez tego rig nie odpowiada;
2. `USE-CANDIDATE` (nominacja) dopiero po prawdziwym ruchu przychodzącym;
3. DTLS **aktywny klient**, cert ECDSA P-256, pin SHA-256 z DESCRIBE,
   `use_srtp` profil 0x0001 w ClientHello;
4. SCTP (usrsctp AF_CONN nad DTLS) + 8 kanałów DCEP (sid 0,2,4,6,8,10,12,14)
   przed PLAY; dopiero `sctp_up` pozwala wysłać PLAY;
5. po PLAY feedback: RR 1/s (sid 14), ACK/frame z `first_packet_time_ms`
   jako f64 względem transport origin, QoS 20/s, keepalive 3/s — bez tego
   serwer zatrzymuje wideo po ~10 s.

Zasada z poprzednich projektów: gdy `rx=0` / timeout DTLS mimo poprawnego
kodu, **nie zgadujemy** — robimy `pktmon`/pcap i porównujemy z działającym
binarium na dzisiejszej sieci. To następny krok, nie więcej zmian „na ślepo".

### 10a. Wyniki przechwytów pktmon (2026-11-27)

Pliki w `captures/` (gitignored): `ref_rust.pcapng` (543 k pakietów, klient
Rust operatora), `probe_handshake.pcapng` (415 k, działający `stream_probe.exe`
z `probe_kit`), `kobuz*.pcapng` (nasze próby).

Porównanie STUN (bajt po bajcie):

| Cecha | probe (działa) | kobuz |
|---|---|---|
| USERNAME video | `2749905347998:5tyS` (13+1+4) | `…47998:xxxx` (po poprawce identyczny kształt) |
| USERNAME bundle | `…47999:xxxx` | jw. |
| Atrybuty fazy NATT | USERNAME + MESSAGE-INTEGRITY + FINGERPRINT | jw. po poprawce |
| Liczba pakietów | 6 na tik 20 ms | 6 na tik 20 ms po poprawce |
| FINGERPRINT | CRC32 nad wiadomością **bez** atrybutu FP, przy polu `length` już końcowym | **błędny** (length powiększony o 8 przed CRC) — poprawione, test w `selftest.cpp` |
| Odpowiedzi serwera | 4404 × XOR-MAPPED-ADDRESS | **0** |

Nawet po poprawce FINGERPRINT i kształtu poświadczeń serwer nie odpowiada na
nasze zapytania STUN (0 odpowiedzi w `kobuz_final.pcapng`). Test wektorowy
`--stun-kat` pokazał, że znamy poprawny algorytm CRC, ale nie udało się
zweryfikować MESSAGE-INTEGRITY: zapis w `09_nvst_handoff.json` nie zgadza się
z poświadczeniami użytymi w przechwyconym zapytaniu probe (probe nadpisuje
telemetrię przy każdym uruchomieniu).

Pozostałe do sprawdzenia (bez zgadywania):
1. wyciągnąć faktyczne `icePasswordV2` z **tej samej sesji** co pcap i
   zweryfikować HMAC-SHA1 niezależnym kodem;
2. dopasować ClientHello: probe oferuje 2 szyfry (`0xc02b`, `0xc02c`) i 3
   profile `use_srtp` (`0x0008`, `0x0007`, `0x0001`); nasz mbedTLS oferuje
   104 szyfry i tylko `0x0001`;
3. dopiero po odpowiedzi STUN oczekiwać HelloVerifyRequest i dalej DTLS.

Niezależnie od bramki: potok dekodowania jest gotowy do podłączenia — FFmpeg
pod goldmont zmierzony na 118 fps całego pipeline'u w archiwum projektów.

### 10b. Audyt 4 subagentów (2026-11-27) — ostateczna lista przyczyn

Subagenci przeanalizowali: `KarnyNow/source/apollonow`, `gfn-session-kit`,
`karnynow/streamer` (C11 z PLAY 200) oraz `N3350Now/vendor/opennow-streamer`.

**Przyczyna nr 1 (0 odpowiedzi STUN):** w `stun.cpp` przy MESSAGE-INTEGRITY
pole `length` było liczone jako `message.size() + 24`, a `message.size()`
zawiera już 20-bajtowy nagłówek. Poprawnie (OpenNOW `nvst.rs:5102` i C11
`kn_sock.c:518`): `message.size() - 20 + 24` = `size + 4`. HMAC był liczony
nad innym nagłówkiem niż rekonstruowany przez serwer → pakiet odrzucany bez
odpowiedzi. **Poprawione.**

**Przyczyna nr 2:** `USE-CANDIDATE` miałem jako `0x000c` (to NONCE); poprawnie
`0x0025` (C11 `kn_sock.h:210-214`). **Poprawione.**

**Przyczyna nr 3:** DCEP PPID — C11 z PLAY 200 używa `DCEP=50`, `STRING=51`,
`BINARY=53` (`kn_sctp.h:68-73`). Moja tymczasowa zmiana na 51 została cofnięta.

** remaining (do wdrożenia / weryfikacji live):**
- świeży, losowy transaction ID dla każdego STUN (referencja: `knvstd_main.c:5902`);
- USERNAME wideo z `x-nv-ping-payload` z SETUP, bundle z ufraga **V1-first**
  + `serverBundlePort` (`kn_rtsp.c:933-990`) — zaimplementowane;
- `X-GS-ClientPort=49005-49006` w `Transport:` SETUP — zaimplementowane;
- ciągły pump (3 STUN + 1 NATT / 20 ms przed DTLS, 100 ms po) przez cały
  ANNOUNCE→PLAY, nie jednorazowy burst przed ANNOUNCE;
- DTLS: pinning fingerprintu (`VERIFY_OPTIONAL` + callback) i ograniczenie
  listy szyfrów; C11 pokazuje, że 104 szyfry same w sobie nie blokują PLAY;
- keepalive WSS (ping/pong co 2 s) — brak; w archiwum brak keepalive powodował
  zatrzymanie sesji po ~5 min, ale nie sam brak odpowiedzi STUN;
- po PLAY: RR 1/s, ACK/frame z `first_packet_time_ms`, QoS 20/s — inaczej
  serwer zatrzymuje wideo po ~10 s.

Uwaga metodyczna: raport N3350Now podał `USE-CANDIDATE=0x8029` i `DCEP PPID=51` —
to nie zgadza się z przechwytem tshark (`0x0025`) ani z kodem C11, który faktycznie
miał PLAY 200. Przyjąłem wersję potwierdzoną bajtowo, nie „z dokumentu".

### 10c. Debug telemetry 1:1 i ostatnia niewiadoma (2026-11-27)

Dodano `src/common/debug_log.{h,cpp}` — pliki w `kobuz_debug/` w formacie
identycznym z `probe_kit/telemetry_dump` (`t_us,t_ns,dt_us <message>`).
KLOGicki: `lifecycle`, `signaling`, `crypto`, `transport`, `recovery`.

Sekwencja z ostatniego biegu (kobuz_debug):
```
0.43 s  OPTIONS/DESCRIBE/SETUP = 200, SDP 217853 B
4.40 s  NATT: bundle 5 odpowiedzi, inbound_stun=1, USE-CANDIDATE wysłany
4.41 s  DTLS handshake start
4.50 s  DTLS handshake OK
4.60 s  SCTP DTLS OUT 104 B (INIT, chunk 0x01) — brak INIT_ACK
7.64 s  PLAY = 400
```

Dla porównania telemetry działającego probe (`13_transport_events.log`):
```
5.634769 s TransportReady("dtls")
5.634773 s TransportReady("sctp")   <- 4 us po DTLS
5.634804 s InputReady(3)
5.575 s   PLAY 200
```

**Ostatnia hipoteza (do weryfikacji, nie do wdrożenia w ciemno):** u działającego
klienta SCTP jest „ready" praktycznie w chwili DTLS ready (4 µs). To sugeruje,
że rig może inicjować asocjację SCTP sam (my wysyłamy INIT i czekamy na ACK).
Nasza implementacja zawsze robi `usrsctp_connect` jako klient. Kolejny krok to
sprawdzenie, kto wysyła pierwszy INIT — wymaga odszyfrowania DTLS (eksport
master secret z mbedTLS i wczytanie klucza do tshark: `dtls.keylog_file`),
a nie kolejnej zmiany parametrów.

Pozostałe poprawki wdrożone w tym etapie: bramka ClientHello na real inbound
STUN (`RTSP.md`, nvst.rs:8196), demux DTLS/STUN z kolejką wstrzykiwania
do mbedTLS, kolejka TX usrsctp → mbedTLS (single-thread rule z `SCTP.md` §4),
`X-GS-ClientPort` w SETUP, świeży TID dla każdej transakcji, V1-first ufrag.

### 10d. Porównanie SCTP z działającym klientem Rust (instrumentowany probe)

Na branchu `feat/deep-telemetry-probe` w `N3350Now` dodano logowanie
`KD_SCTP TX` w `vendor/opennow-streamer/str0m/src/lib.rs` (SctpEvent::Transmit,
SctpEvent::Open). Zbudowano `target/release/stream_probe.exe` i uruchomiono na
żywym seacie (`captures/rust_probe_sctp.log`):

```
KD_SCTP TX len=40  head=[13 88 13 88 00 00 00 00 <crc> 01 00 00 1a ...]  <- INIT
KD_SCTP TX len=64  head=[... 0a 00 00 ...]                                <- COOKIE_ECHO
KD_SCTP OPEN id=0/2/4/6/8/10 ...
```

Kolejność: INIT → COOKIE_ECHO → DCEP OPEN (PPID 50) → dane. Telemetry probe
pokazuje `TransportReady("dtls")` i `TransportReady("sctp")` w odstępie 4 µs —
str0m uznaje SCTP za uruchomiony natychmiast po `start_sctp(true)`.

Nasz klient po wyłączeniu niepotrzebnych rozszerzeń usrsctp (AUTH, ASCONF,
RECONFIG, NRSACK, PKTDROP, ECN; PR-SCTP zostawiony) wysyła INIT **44 B**,
czyli niemal identycznie jak referencyjne 40 B. Mimo to brak INIT_ACK i
jakichkolwiek `SCTP APP RX`, `sctp_up` nie następuje, PLAY = 400.

Różnica, której nie udało się jeszcze zobaczyć, jest więc nie w rozmiarze INIT,
lecz w szczegółach parametrów INIT albo w warstwie DTLS (PPID/epoch/reliability).
Wymaga pełnego zrzutu bajtów INIT obu klientów — instrumentowanie Rust wypisuje
na razie tylko pierwsze 16 B, więc trzeba je rozszerzyć do pełnego pakietu i
powtórzyć budowę (~27 min). Nie zrobiono tego, żeby nie zgadywać dalej.

### 10e. PEŁNY DIFF INIT (uzyskany po rozszerzeniu instrumentacji)

`captures/rust_probe_fullinit.log` (Rust, działa), `KOBUZ_SCTP_DEBUG=1` (kobuz):

```
Rust  40 B: 13 88 | 13 88 | 00000000 | CRC |
             01 00 001a | <tag> | 00100000 | ffff ffff | <tsn> |
             80 08 00 06 82 c0 00 00
kobuz 44 B: 13 88 | 13 88 | 00000000 | CRC |
             01 00 001d | <tag> | 00100000 | ffff ffff | <tsn> |
             c0 00 00 04 | 80 08 00 05 c0 00 00 00
```

Różnice (obie w części opcjonalnej INIT):
1. kobuz dodaje parametr `0xC000` (Forward-TSN Support, 4 B);
2. w `0x8008` (Supported Extensions) kobuz reklamuje tylko `c0`,
   Rust reklamuje `82 c0` (I-FORWARD + FORWARD-TSN).

Porty (5000↔5000), vtag=0, a_rwnd=1 MiB, OS/MIS=65535 i początkowy TSN
są identyczne. Rig odrzuca nasz INIT najprawdopodobniej właśnie przez te
dwa parametry. Kolejna zmiana (do wykonania na podstawie tego diffu, nie
na ślepo): wyłączyć dodatkowy parametr `0xC000` i dodać extension `0x82`
do listy reklamowanej przez usrsctp — albo zbudować INIT ręcznie wg
powyższego wzoru 40 B, rezygnując z domyślnego serializer-a usrsctp.

### 10f. Wdrożenie diffu i wynik (ISTOTNE)

Wdrożono w vendored usrsctp:
- wyłączono emisję parametru `0xC000` (`SCTP_PRSCTP_SUPPORTED`) w INIT
  (`#if 0` z komentarzem w `sctp_output.c`);
- lista rozszerzeń w `0x8008` to teraz dokładnie `82 c0` w tej kolejności;
- `SCTP_IFORWARD_CUM_TSN` zostało przy `0xc2` (zmiana na 0x82 koliduje
  z `SCTP_STREAM_RESET` w `sctp_input.c`) — `0x82` wstawiono tylko do listy.

Po przebudowie `KOBUZ_SCTP_DEBUG=1` pokazuje:
```
13,88,13,88,00,00,00,00,<crc>,01,00,00,1a,<tag>,00,10,00,00,ff,ff,ff,ff,
<tsn>,80,08,00,06,82,c0,00,00
```
To **bajt w bajt ten sam szkielet co INIT działającego klienta Rust**
(`captures/rust_probe_fullinit.log`): 40 B, chunk length `0x1a`, te same
porty/vtag/a_rwnd/OS/MIS i ten sam parametr `80 08 00 06 82 c0 00 00`.

Mimo to: brak INIT_ACK, brak `SCTP APP RX`, `sctp_up` nie następuje, PLAY 400.
Wniosek z tamtego momentu („przyczyna nie leży w DTLS") wymaga korekty —
patrz §10g.

### 10g. Pełna sekwencja SCTP z działającego klienta (zautomatyzowany bieg)

`tools/run_session.ps1` wykonuje w jednym procesie: ciche odświeżenie tokenu
(client_token z konta Rust) → CloudMatch create/polls/RESUME → handoff →
natychmiast uruchomienie instrumentowanego `stream_probe`. Dzięki temu
opóźnienie AI nie zabija już seatu. Log: `captures/auto_rust3/rust_probe.log`.

Kluczowa sekwencja (z `KD_*`):

```
KD_DTLS CONNECTED
KD_DTLS KEYING profile=SRTP_AEAD_AES_256_GCM     <- 0x0008, NIE 0x0001!
KD_SCTP TX len=40     INIT (vtag=0)
KD_DTLS APPDATA RX len=44   chunk 0x01 INIT      <- SERWER takze inicjuje
KD_DTLS APPDATA RX len=96   chunk 0x02 INIT_ACK (vtag=0x106ad662)
KD_SCTP TX len=64     COOKIE_ECHO (0x0a)
KD_DTLS APPDATA RX len=16   chunk 0x0b COOKIE_ACK
KD_SCTP TX len=64     DATA (DCEP OPEN)
KD_DTLS APPDATA RX len=28   chunk 0x03
KD_SCTP OPEN id=0/2/4/6/8/10
... dane w DATA 1088 B ...
Transport result: stream_seconds=12 frames=1876 h264=745 decoded=745
```

Dwie rzeczy, których nasz klient nie ma:
1. **Profil DTLS-SRTP to 0x0008** (`SRTP_AEAD_AES_256_GCM`), nie `0x0001`.
   mbedTLS 3.6 oferuje tylko profile CM, więc negocjujemy 0x0001.
2. **Rig sam wysyła INIT** — mamy kolizję INIT, którą str0m obsługuje
   (INIT → INIT_ACK → COOKIE_ECHO → COOKIE_ACK). Nasz usrsctp wysyła INIT
   i czeka, ale nie widzi żadnych `APPDATA RX`.

To dwa konkretne, zmierzone kandydati do wyeliminowania — bez zgadywania.
Wszystkie poprawki z §10e/10f zostają w kodzie, bo są zgodne z wzorcem.

### 10h. Warstwa STUN wykluczona testem KAT

`tools/kat_stun.py` bierze żądania Binding z `captures/probe_handshake.pcapng`
(działający klient), dobiera do nich poświadczenia z telemetrii i odtwarza
je naszym `build_binding_request()` przez `kobuz --stun-kat`.

Wynik dla żądań `NatOnly` (76 B): **KAT: ZGODNY bajt w bajt**, mimo
różnych transaction_id:

```
expected: 000100382112a442983e008f...00080014 9cd6afb4... 80280004 661e74e4
built:    000100382112a442983e008f...00080014 9cd6afb4... 80280004 661e74e4
```

To wyklucza: USERNAME, MESSAGE-INTEGRITY (HMAC-SHA1 z `remoteIcePassword`)
oraz FINGERPRINT (CRC32). Poświadczenia z DESCRIBE (`V2 + serverBundlePort`,
`pingPayload`, hasło 36 zn.) również mają dokładnie taką samą postać jak
w telemetrii probe’a.

Żądania `IceCheck` działającego klienta (96 B) miały inną kolejność
atrybutów: `ICE-CONTROLLING` **przed** `PRIORITY`, losowy tie-breaker
(`5e10657a21791ed4`) i priorytet `6efffeff`. Nasz kod dawał odwrotną
kolejność i stały tie-breaker. Poprawione w `stun.cpp`; `stun_kat()` przyjmuje
teraz tryb, priorytet i tie-breaker jako argumenty, więc `tools/kat_stun.py`
sprawdza wszystkie trzy warianty. Wynik: **KAT: ZGODNY** dla `nat` (76 B),
`icecheck` (96 B) i `nominated` (100 B).

Timeline z `tools/analyze_stun_sequence.py` na `probe_handshake.pcapng`:

```
t=0.445  pierwszy NatOnly        (49005 -> 5004)
t=0.467  pierwszy IceCheck       (49006 -> 5004, prio 6efffeff)
t=2.249  pierwszy Nominated      (USE-CANDIDATE)
t=2.249  pierwszy ClientHello    (DTLS startuje w tej samej milisekundzie)
t=2.258  odpowiedź DTLS serwera
t=2.281  pierwsze appdata od serwera
```

Kobuz wysyłał tylko `NatOnly`, a nominację uzależniał od otrzymania Binding
Success. Przy `video 0, bundle 0 odpowiedzi` oznaczało to **brak
USE-CANDIDATE w ogóle**. Zmienione: wczesny `IceCheck` w pierwszych trzech
tikach i nominacja co 5 tików niezależnie od odpowiedzi.

### 10i. Gniazdo bundle nie było czytane po DTLS handshake (naprawione)

`pump_tick()` czytał `bundle_socket` i robił `dtls.inject_datagram()`, ale był
przekazywany **wyłącznie** jako `on_wait` do `dtls.handshake()`. Po powrocie z
handshake’u nikt już nie czytał UDP:

- pętla `while (!sctp.connected())` wołała tylko `dtls.read_app()`, które czyta
  z kolejki zapełnianej przez `pump_tick()` — czyli zawsze pustej;
- pętla PLAY i główna pętla odbioru miały ten sam problem.

Skutek: INIT_ACK/COOKIE_ACK od serwera zostawały w buforze systemu, a w logu
widzieliśmy `SCTP nie ustanowiony` mimo poprawnego INIT-u na kablu.

Naprawa: wydzielone `drain_bundle()` (bez wysyłania STUN) wywoływane w każdej
pętli po handshake, a `sctp.poll()` w pętli SCTP teraz **zawsze** (opróżnia
także kolejkę TX z INIT-em). Okno oczekiwania wydłużone z 250 ms do 2500 ms
zgodnie z D-t5.

### 10j. Negocjacja DTLS jest już identyczna, a serwer i tak zamyka

Log z `captures/auto_kobuz_srtp` (`kobuz_debug/dtls.log`):

```
HANDSHAKE OK cipher=TLS-ECDHE-ECDSA-WITH-AES-128-GCM-SHA256   (0xc02b)
SRTP profile=0x0008                                            (AEAD_AES_256_GCM)
RECORD RX len=39 head=15fefd0001000000000001001a...            (close_notify)
```

Własny błąd instrumentacji (nie z żadnego projektu referencyjnego):
`video_ok`/`bundle_ok` porównywały odpowiedzi STUN **wyłącznie z ID wygenerowanymi
w bieżącym tyku 20 ms**. Odpowiedź przychodząca 30–50 ms później była
odrzucana, stąd `video 0, bundle 0 odpowiedzi` przy `inbound_stun=1`.
Poprawione na bufor ostatnich 300 ID (~6 s). To wyjaśnia, dlaczego logi
sugerowały brak odpowiedzi, którego nie było na kablu.

Serwer wybiera dokładnie ten sam szyfr i profil co u działającego probe’a
(`captures/ref_ch.pcapng`, `KD_DTLS KEYING profile=SRTP_AEAD_AES_256_GCM`).
Ograniczenie listy szyfrów do `c02b/c02c` w `dtls_client.cpp` nie zmieniło
wyniku: `close_notify` nadal przychodzi **~80 ms po HANDSHAKE OK**, zanim
nasz INIT zostaje zakolejkowany (`SCTP DTLS OUT bytes=40`).

Wniosek: przyczyna nie leży już w negocjacji DTLS ani w profilu SRTP.
Pozostaje sekwencja/časowanie warstwy wyżej (STUN/ICE lub moment pierwszego
SCTP) albo brak jakiegoś zachowania, które mają działające projekty
`apollonow` i `karnynow/streamer` — do porównania.

### 10k. Prawdziwa przyczyna 80-ms okna: inicjalizacja usrsctp po handshake

Znaczniki czasu z `kobuz_debug/recovery.log` (bieg bezpośredni na żywym
handoffie):

```
4346694  HANDSHAKE OK
4346825  SCTP start begin
4443838  SCTP start done  (INIT zakolejkowany przez usrsctp)  <- +97 ms
4444037  RECORD RX 15 fefd ...   (close_notify od serwera)
4444145  RECORD TX type=23 ...   (nasz INIT)
```

To nie jest zgadywanie: `usrsctp_init()` + `usrsctp_socket()` + `setsockopt`
+ `bind` + `connect` zajmują ~97 ms i dotąd działy się **po** DTLS handshake.
Serwer zamykał DTLS dokładnie w tym oknie, zanim nasz INIT w ogóle trafił
do mbedTLS. Stąd PLAY 400 mimo poprawnego INIT-u i poprawnej negocjacji.

Naprawa: `sctp.start()` przeniesione **przed** `dtls.handshake()`; pierwszy
`sctp.poll()` zaraz po handshake wysyła INIT w tej samej iteracji co
`dtls_ready`. Dokładnie tak robi `nvst.rs:8318-8339` (`Event::Connected`
→ `start_sctp(true)` + 8 kanałów) i `knvstd_main.c:6088-6120`.

Dodatkowo fingerprint własnego certu jest teraz wielkimi literami, zgodnie
z `nvst.rs:5791` (`nvst_fingerprint_hex`), żeby zlikwidować ostatnią
rozjazdę w ANNOUNCE.

Ustalenia z analizy `apollonow` i `karnynow/streamer` (potwierdzają powyższe):

- **Nie ma gotowego stosu, który by tu pomógł**: działająca ścieżka C11
  używa mbedTLS 3.6 + usrsctp AF_CONN — tego samego co kobuz.
- `use_srtp` w działającym natywnym biegu = **0x0001** (`srtp_prof:1`),
  nie `0x0008`; 0x0008 to profil wideo z klucza ANNOUNCE, odrębny od DTLS.
- INIT **musi** wyjść w iteracji `dtls_ready`, inaczej rig odpowiada 400.
- Po handshake DTLS musi być dalej odpytywany (inaczej INIT-ACK zostaje
  nieodczytany — ten sam błąd co nasz brak `drain_bundle()`).
- PLAY dopiero po `sctp_up` (100 ms head start + 2500 ms wait + 250 ms settle).
- `USE-CANDIDATE` dopiero po prawdziwym ruchu przychodzącym (my mamy
  `inbound_stun=1` i 333 odpowiedzi, więc ten warunek jest spełniony).

Własny crash (0xC0000005) po dodaniu keepalive: `keepalive_tick` przechowywał
kopię `fresh_transaction`, która ma referencję do `std::mt19937 rng`
z lokalnego bloku `if`. Po wyjściu z bloku `rng` był martwy i pierwsze
wywołanie po handshake czytało zwolnioną pamięć. Przeniesione `rng` do
zakresu funkcji — crash zniknął.

### 10l. SUKCES — PLAY 200 i pełny strumień (2026-11-27 19:38)

Bieg `captures/auto_kobuz_fixed2/kobuz.log` (czysty C++20, mbedTLS + usrsctp,
bez str0m):

```
NATT video 0, bundle 311 odpowiedzi, inbound_stun=1
DTLS 1.2 handshake OK
SCTP UP (8 kanałów DCEP)
PLAY proba 1: 200 OK
PLAY 200 — odbieram wideo
SCTP msg sid=0 ppid=50 bytes=1        <- DCEP OPEN ack
SCTP msg sid=0 ppid=53 bytes=6 .. 567 <- dane sterujące z riga
AU #1 .. #598
Podsumowanie: 7148 pakietow, 7148 uwierzytelnionych, 598 access unit,
0 odrzuconych
rc=0
```

Zestaw zmian, które razem odblokowały transport (wszystkie oparte na
pomiarach z tego i poprzednich biegów):

1. **KAT STUN** — `nat`/`icecheck`/`nominated` bajt w bajt z działającym
   probe’em; poprawiona kolejność atrybutów i tie-breaker.
2. **Liczenie odpowiedzi STUN** z bufora 300 ID (poprzedni licznik 20 ms
   fałszował `video 0, bundle 0`).
3. **Keepalive STUN + USE-CANDIDATE po DTLS-ready** (co 100 ms), zgodnie z
   `knvstd_main.c:5883-5897`.
4. **`srtp_prof:1` (0x0001)** w DTLS `use_srtp` — jedyny profil
   wynegocjowany w udanym natywnym biegu C11; 0x0008 dotyczy wideo
   z klucza ANNOUNCE, nie DTLS.
5. **Fingerprint wielkimi literami** (`nvst_fingerprint_hex`, `nvst.rs:5791`).
6. **`drain_bundle()` w każdej pętli po handshake** — bez tego INIT_ACK
   zostawał w buforze UDP (§10i).
7. **`sctp.poll()` w każdej iteracji** + natychmiastowy flush po starcie.
8. **Fix use-after-free**: `rng` przeniesiony poza blok `if`, bo
   `keepalive_tick` trzymał lambdę z do niego referencją (crash 0xC0000005).

### 10m. Input — port z działającego N3350Now (nie zgadywany)

Źródło: `N3350Now/vendor/opennow-streamer/transport/src/nvst_input.rs`
i `src/input/nvst_input.cpp`. Na SCTP nie idzie surowy pakiet HID, tylko
ramka `0x0206` z zagnieżdżonym pakietem `0x0e`:

- mysz relatywna typu 7 → **44 B**, `dx/dy` BE, jeden timestamp u64 **LE**,
  **SID 6, unordered, PPID 53** (PR-SCTP 300 ms),
- klawisz typu 3/4 → **52 B**, `vk/mods` BE, **dwa** timestampy LE,
  **SID 0 reliable, PPID 53**,
- przycisk myszy 8/9 i wheel 10 → 44 B, **SID 0 reliable**,
- keepalive `0x0200` co 3 s (`0002040000000000`),
- jiggle `mouse_relative(1,0)` co 2 s, symulowane kliknięcie co 5 s —
  niezależnie od focusu (tak jak w anti-AFK w Rust).

Golden testy w `kobuz --selftest` porównują bajty z wektorami z Rust:
`06022800...0a070000000018001800...3013860100000000` (mysz) oraz
`06023000...12030000000041000100...b1155b01...` (klawisz). Oba zielone.

Po `PLAY 200` wysyłamy 8 komunikatów aktywacji (dokładne wektory golden),
potem uruchamiamy wątek anti-AFK. Cel testu 600 s: sprawdzić, czy serwer
przestanie nas kopać za bezczynność (`0x104` → `0x109`/`0x38`).

### 10n. SRTP — błąd przy zawijaniu numeru sekwencji (znaleziony w teście 600 s)

Bieg `captures/auto_kobuz_10min`: sesja przetrwała 600 s z inputem i
anti-AFK (`rc=0`, AFK-kick ominięty), ale:

```
stats packets=422462 auth=65515 rejected=356947 frames=5557
```

`auth` zatrzymało się dokładnie przy **65515 ≈ 65536** — czyli przy pierwszym
zawinięciu 16-bitowego numeru sekwencji RTP. Przyczyna w `srtp.cpp`:

```cpp
if (sequence < highest_sequence_ && highest_sequence_ - sequence > 4096) ++rollover_counter_;
```

Po `65535 → 0` ROC rósł przy **każdym** kolejnym pakiecie, bo
`highest_sequence_` zostawało na 65535. IV AEAD był więc za każdym razem
inny i wszystkie pakiety odrzucał tag GCM.

Naprawa: liczymy `extended = (ROC << 16) | sequence`, aktualizujemy
`highest_extended_` i zwiększamy ROC tylko przy prawdziwym zawinięciu
(z kandydatem w oknie 32768).

**Potwierdzone:** bieg z inputem i anti-AFK (`captures/auto_kobuz_10min5`)
osiągnął **229 237/229 237 uwierzytelnionych, 0 odrzuconych** przy
~19 625 AU, zanim został zatrzymany ręcznie na życzenie operatora.
Zawijanie 65 536 jest więc zamknięte — to był ostatni bloker długiej sesji.

### 10o. Live input zalewa serwer — przyczyna zamrożenia (2026-11-28)

Bieg z prawdziwym Raw Inputem (`captures/auto_kobuz_liveinput`):
`live_input` rosło do **3306 zdarzeń w ~15 s** (>200/s), a potem:

```
stats packets=10356 auth=10356 frames=878 live_input=3070 (+586/s)
stats packets=10356 auth=10356 frames=878 live_input=3306 (+0/s)
RECORD RX len=39 head=15fefd...   <- close_notify od serwera
SCTP DTLS OUT bytes=1272 ... (odstępy 5 s, 19 s, 32 s — kolejka TX zatkana)
```

Wzorzec z `N3350Now`: raw input ma kolejkę 256 wiadomości / 64 KiB i
odrzuca nadmiar ruchu myszy. My wysyłaliśmy każde zdarzenie osobnym
pakietem SCTP i bez parametru PR-SCTP TTL, którego kanał SID 6 oczekuje
(`MaxPacketLifetime(300)` z DCEP).

Naprawa: koalescencja `dx/dy` do jednej paczki na 16 ms oraz
`sctp_sendv(..., SCTP_SENDV_SPA)` z `pr_policy=SCTP_PR_SCTP_TTL`,
`pr_value=300` dla SID 6.

**Potwierdzone:** bieg `captures/auto_kobuz_liveinput2` z prawdziwym
Raw Inputem wytrzymał 120 s przy **22861 zdarzeniach wejściowych**:
43822/43822 pakietów uwierzytelnionych, 7187 AU, 0 odrzuconych, `rc=0`.
Nie było `close_notify`. Zamarznięcie z 3306 zdarzeń nie wróciło.

Uwaga do warstwy rekordów DTLS: instrumentacja `KLOG("dtls", "RECORD TX …")`
w `bio_send` pokazuje tylko typ **pierwszego** rekordu w datagramie, bo
mbedTLS pakuje kilka rekordów (np. CCS i Finished) do jednego datagramu.
Brak osobnej linii `type=20` w logu **nie oznacza**, że CCS nie został
wysłany — potwierdza to numer sekwencji `epoch=1 seq=2` na pierwszym
`application_data`. Ten trop jest zamknięty.

## 10p. Audio — klucze z DTLS, nie z handoffu (2026-11-28)

Handoff JSON (`srtpAesKeyHex`/`srtpSaltHex`) opisuje **wideo Mjolnir**
(AEAD_AES_256_GCM_8, tag 8 B). Audio w bundle'u to osobna domena SRTP:
klucze pochodzą z eksportera **RFC 5705 / RFC 5764** (`EXTRACTOR-dtls_srtp`)
z `master_secret` sesji DTLS i randomów ClientHello/ServerHello.

- Nasz klient negocjuje profil DTLS-SRTP **0x0001** (`SRTP_AES128_CM_HMAC_SHA1_80`),
  co potwierdza `kobuz_debug/dtls.log: SRTP profile=0x0001` i cipher
  `TLS-ECDHE-ECDSA-WITH-AES-128-GCM-SHA256` (PRF SHA-256). Rust/str0m w
  `captures/auto_rust3/rust_probe.log` negocjuje `SRTP_AEAD_AES_256_GCM`.
- KMI dla 0x0001 ma **60 B**: `[client_key(16) | server_key(16) |
  client_salt(14) | server_salt(14)]`. Odbiór (server→client) bierze
  `KMI[16..32]` i `KMI[46..60]` (klient jest DTLS active).
- Sesyjne klucze SRTP: RFC 3711 KDF z labelami 0x00 (szyfr), 0x01 (HMAC),
  0x02 (salt). Uwierzytelnianie: HMAC-SHA1 nad `RTP || ROC`, tag 10 B.
- RED (RFC 2198): PT 63 otacza Opus PT 111. Nagłówek bloku redundantnego
  to 4 B (`0x80|111`, 14-bit offset, 10-bit długość), pierwotny to 1 B.
  Luki w sekwencji uzupełniamy **ostatnimi** blokami redundantnymi
  (najbliższymi w czasie), potem pierwotny — wzorzec z `nvst.rs:6629-6688`.

**Pułapka opóźnienia:** 200 ms nie bierze się z WASAPI samego w sobie,
lecz z wołania `render()` tylko przy przyjściu pakietu Opus. Wtedy
`GetCurrentPadding()==0`, rośnie licznik underrunów i adaptacyjny pre-roll
idzie do sufitu 200 ms. Wzorzec z Rusta: pompa co **10 ms** niezależnie od
pakietów, start od 80 ms, floor 60 ms, krok 5 ms, stabilizacja 20 s.
W implementacji C++ (`src/media/audio_player.cpp`) jest dokładnie tak,
bez `Stop()+Reset()` przy underrunie.

### Weryfikacja eksportera (2026-11-28)

`python tools/check_audio_kmi.py` przelicza TLS 1.2 PRF (P_SHA256) z
`kobuz_debug/dtls_keys.txt` i `dtls_randoms.bin` i porównuje z KMI
zapisanym przez klienta. Wynik: bajt w bajt zgodny, odcisk
`SHA-256(KMI)=1461d606df46039f` identyczny z logiem `kobuz_debug/crypto.log`.
Eksporter jest więc wykluczony jako źródło błędu dekrypcji audio.

## Pułapka: lambdy przechowujące referencje do zmiennych z bloku `if` (2026-11-28)

`pump_tick`, `drain_bundle` i `keepalive_tick` to `std::function` zdefiniowane
**przed** blokiem `if (remote_password_attr && ...)`, ale przypisywane wewnątrz
niego. Każda zmienna z tego bloku przechwycona przez `[&]` staje się po wyjściu
z bloku **wisącą referencją**. Objawy: losowy `0xC0000005` po kilku sekundach
strumienia, w miejscach niezwiązanych z audio (`parse_binding_success`,
`AudioRx::push`) — w rzeczywistości wywoływany był zniszczony obiekt lambda.

Ofiary znalezione i przeniesione poza blok: `rng` (był już opisany w komentarzu),
`route_bundle`, `matches`, `recent_video_ids`, `recent_bundle_ids`. Zmienne
przechwytywane **wartością** (`video_creds`, `bundle_creds`, `tie_breaker`,
`fresh_transaction`) są bezpieczne.

Zasada: jeśli lambda trafia do `std::function` żyjącej dłużej niż blok,
wszystko, co przejmuje przez referencję, musi być zadeklarowane poza blokiem.

### Stan audio na 2026-11-28 (szczery)

Zaimplementowano: eksporter RFC 5705, AES-128 CM/HMAC-SHA1_80, RED/Opus,
WASAPI z pompa 10 ms. **Dekrypcja audio z live sesji nadal nie działa** —
wszystkie probowane warianty klucza odrzucaja tag SRTP.

Co jest zweryfikowane:
- PRF eksportera: `tools/check_audio_kmi.py` odtwarza KMI bajt w bajt;
  randomy z kapituli/serwera zweryfikowane z keylogiem i `dtls.log`
  (`tools/check_server_random.py`).
- KDF i IV AES-CM: `audio_srtp_selftest()` przechodzi wektory RFC 3711 B.2/B.3.
- Poprawiony blad IV: RFC 3711 uzywa `IV=(salt<<16)^(SSRC<<64)^(i<<16)`,
  czyli SSRC na bajtach 4..7, ROC 8..11, SEQ 12..13 (poczatkowo bylo o 2 B
  przesunięte).
- RTP audio istnieje i ma sensowna strukture: PT 63, SSRC 1 w naglowku,
  znacznik czasu +240 co 5 ms.

Co nie jest wyjasnione: serwer najwyrazniej uzywa innego materialu kluczowego
niz KMI z naszej sesji DTLS (probowane: obie polowki, 60/88/56 B, CM/GCM,
tag 4/8/10/16, MKI 0..16, Klucz z ANNOUNCE, roznate etykiety KDF, brute-force
SSRC 16-bit). Kolejny krok to porownanie KMI z dzialajacego klienta Rusta
(str0m/dimpl) dla tej samej sesji — w kodzie Rusta logowany jest tylko profil,
wiec trzeba dodać log odcisku `km_bytes`.

### Input: skok kursora przy zmianie fokusu (2026-11-28)

Objaw (z sesji sondy Rusta): wielokrotne ruchy myszy „nie reagowaly", a po
aktywacji okna kursor skoczyl o kilkaset pixeli. Przyczyna: input byl
zerowany przez focus gate, ale niezflushowana delta `pending_dx/pending_dy`
i maska modyfikatorow zostawaly w starym stanie; po powrocie fokusu
odpalaly naraz. W kliencie C++ dodano wyzerowanie obu przy przejsciu
focus/off i przy otwarciu overlayu (`InputPump`).

Uwaga: w kliencie Rusta anti-AFK nadal wysyla `mouse_relative(1,0)` co 2 s
(`stream_probe.rs:1127-1135`), co moze kumulowac sie z prawdziwym ruchem.
W kobuzie anti-AFK to F13 (VK 0x7C) co 60 s i wylacznie przy overlayzie.
Stary komunikat startowy „anti-AFK (jiggle 2 s, klik 5 s)" byl nieprawdziwy
— poprawiony na „anti-AFK F13 tylko w overlayzie".

### Rozwiązanie zagadki audio: zły offset saltu w KMI (2026-11-28)

`AudioSrtpReceiver::set_material` pobierał server-write salt z offsetu
`key_length + salt_length`, aleRFC 5764 uklada KMI jako
`[client_key(K) | server_key(K) | client_salt(S) | server_salt(S)]`.
Prawidlowy offset polowki serwera to `2*K + S` (klienta: `2*K`).
Przez to wszystkie wczesniejsze probyy uzywaly niewlasciwego saltu i zadna
odmiana profilu/tagu nie moga byla zadziałać.

Dowód: po poprawce `kobuz --audio-probe` na zrzucie z klienta Rusta
(KMI 88 B, profil AEAD_AES_256_GCM) daje **8/8 uwierzytelnionych**
pakietów z naglowkiem RED `0x6f`. Kryptografia (PRF, KDF, IV GCM/CM)
jest więc poprawna — wektory RFC 3711 B.2/B.3 i RFC 7714 16.2.2 przechodzą.

Pozostaje dopasowanie profilunegocjowanego przez nasz klient (0x0001 CM)
do tego, co serwer faktycznie uzywa dla audio (Rust negocjuje 0x0008 GCM).

### Główna przyczyna błędu audio: PRF pomijał pierwszy blok (2026-11-28)

Nasz `tls12_prf_sha256` liczył najpierw `A(2)=HMAC(secret,A(1))`, a dopiero
potem `HMAC(secret,A(2)||label||seed)`. RFC 5246 wymaga odwrotnie:
`P(1)=HMAC(secret,A(1)||label||seed)`, potem `A(2)`. Przez to wyexportowany
KMI był przesunięty o jeden blok SHA-256 i żaden klucz audio nie pasował,
choć testy „własny PRF vs Python" przechodziły (oba miały ten sam błąd).

Dowód: `audio-probe` porównuje nasz PRF z `mbedtls_ssl_tls_prf`
(używanym przez działający C11 `kn_dtls.c`) — po poprawce ZGODNE.
Dodano golden test `dtls_prf_selftest()` w `--selftest`.

W tym samym miejscu eksporter przestał polegać na własnym parsowaniu
ClientHello/ServerHello z kabla — bierze master secret i oba randomy
bezpośrednio z callbacku `mbedtls_ssl_set_export_keys_cb`, tak jak C11.

### HMAC liczony po deszyfracji — ostatni błąd audio (2026-11-28)

Nawet po poprawce PRF i offsetu saltu tag SRTP nadal się nie zgadzał.
`AudioSrtpReceiver::unprotect` deszyfrował payload do wektora `plaintext`,
a potem liczył HMAC-SHA1 z tego wektora. RFC 3711 wymaga odwrotnej kolejności:
najpierw autoryzacja `RTP header || ZASZYFROWANY payload || ROC`, dopiero
potem deszyfracja (C11 robi to w `knsrtp.c:208-238`).

Po zamianie źródła HMAC na surowe bajty datagramu `kobuz --audio-probe`
daje **DTLS/CM profil=0x1 server-half ok=8/8** na zrzucie z własnej sesji.

### Bufor jittera: odrzucanie przyszłych ramek (2026-11-28)

W first live audio SRTP działał (12126/12126), ale `decoded` stawało w miejscu,
a `drop` rósł o ~200/s. Log `submit` pokazał deadline'y ~600 ms w przyszłości:
RTP znacznik czasu wyprzedzał zegar lokalny, więc kolejka nigdy nie podawała
pakietów do dekodera i zrzucała najstarsze przy >8 elementach.

Rozwiązanie (jak w C11 `kn_audio`): brak deadline'ów — dekodujemy pakiety na
bieżąco w kolejce FIFO, a buforowanie czasowe odbywa się na próbkach PCM
przed WASAPI (bounded ~200 ms). Błędy dekodu i drop są teraz logowane.
