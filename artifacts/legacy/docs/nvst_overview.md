# NVST overview — synteza źródeł

Status: **ZWERYFIKOWANE W KODZIE I DOKACH** (analiza OpenNOW + C11, 2026-11-23)
Źródła: `OpenNOW/native/opennow-streamer/` (Rust, działający), `c11_implementation/{KarnyNow,ApolloNow}` (C11, działający), dokumentacja obu.

## 1. Najważniejszy wniosek diagnostyczny

Handshake nie kończy się na ANNOUNCE. **PLAY przed ukończeniem gate'u transportowego zwraca 455/400 i nie ma mediów.**

Kolejność, która działa (potwierdzona w C11 live run 16 i w OpenNOW Rust):

1. WSS `wss://host:322/rtsp` z nagłówkami `x-nv-sessionid`, `content-length: 0`.
2. RTSP: OPTIONS → DESCRIBE → SETUP → **gate transportowy** → ANNOUNCE → (gotowość uwierzytelnionego transportu) → PLAY.
3. Gate transportowy: NATT/STUN co 20 ms, DTLS 1.2 (fingerprint pin, `use_srtp`), SCTP INIT + 8 kanałów DCEP — **wszystko przed PLAY**.
4. Po PLAY: NACK/IDR/RFI, frame-ack, QoS, keepalive — inaczej serwer zatrzymuje strumień po ~10 s.

To jest najbardziej prawdopodobna przyczyna regresji w poprzedniej próbie (wrapper C ABI): pominięcie gate'u lub niewłaściwe przekazanie kontekstu sesji przez ABI.

## 2. Sygnalizacja

- `rtsps://host:322/...` → `wss://host:322/rtsp`, request-target RTSP: `rtsps://host:322`.
- TLS 1.2/1.3, SNI = host, max frame WS 4 MiB.
- WS upgrade: `GET /rtsp HTTP/1.1`, `Upgrade: websocket`, `Sec-WebSocket-Key` (16 B CSPRNG + base64), `Sec-WebSocket-Version: 13`, `x-nv-sessionid: <sid>`, `content-length: 0`. `Sec-WebSocket-Accept = base64(SHA1(key + 258EAFA5-E914-47DA-95CA-C5AB0DC85B11))`.
- RTSP: jedno żądanie na WS Text frame. `CSeq` i `Request-Id` ten sam licznik (start 0 w OpenNOW, 1..5 w C11).
- Wspólne nagłówki: `X-GS-Version: 14.2`, `Host: <authority z portem>`, `x-nv-sessionid`.
- DESCRIBE dodaje `Accept: application/sdp`, `x-nv-abtesting: 2`.
- Odpowiedź: status 200; CSeq lub Request-Id musi się zgadzać; parser toleruje wiodące CR/LF i `\n\n`; 4 MiB limit; 20 s timeout.
- `Session` z DESCRIBE (pierwszy token przed `;`), dodawany do SETUP/ANNOUNCE/PLAY/TEARDOWN.

## 3. DESCRIBE — wymagane pola

- `general.nativeRtcOnBundlePort == 1` — inaczej legacy transport, nieobsługiwany.
- `general.icePasswordV2` (fallback `iceUsernamePwd`) — **obowiązkowy**.
- `general.iceUserNameFragmentV2`, `general.dtlsFingerprintV2`, `general.pingVersion` (domyślnie 6).
- `x-nv-ping` v6 wymaga `x-nv-ping-payload` z SETUP.
- `a=control:` z sekcji `m=video`; `streamid=video/0` → `streamid=video/0/0`.
- `general.disablePlay == 1` → pomijamy PLAY.
- `general.enableUnifiedSocket`, `general.rtcpOnSctp` — modifiers.

SETUP: najpierw pusty `Transport:`, potem `unicast;X-GS-ClientPort=P-(P+1)`. Odpowiedź musi mieć `source=<ip>` i `X-GS-ServerPort=<port>`. **200 bez peera przerywa cały sweep** („alliance poison"), potem 3 retry × 3 s.

## 4. ANNOUNCE SDP (skrót)

Nagłówek: `v=0`, `o=unknown 0 14 IN IPv4 127.0.0.1`, `s=NVIDIA Streaming Client`.
Kluczowe atrybuty: `video[0].clientViewportWd/Ht`, `maxFPS`, `packetSize:1280`, `enableRtpNack:1`, `refPicInvalidation:1`, FEC 20/20/35 %, `vqos[0].bitStreamFormat:0` (H264), `runtime.videoSrtp:1`, `runtime.audioSrtp:0`, `runtime.encryptionKey:<64 hex>`, `runtime.encryptionKeyId:<u32>`, `general.clientBundlePort`, `general.nativeRtcOnBundlePort:1`, `general.rtcVideoOnNativeBundle:0`, `general.rtcAudioOnNativeBundle:1`, `general.iceUserNameFragmentV2`, `general.icePasswordV2`, `general.dtlsFingerprintV2`, `a=ice-ufrag/pwd`, `a=fingerprint:sha-256`, `a=setup:actpass`, `a=candidate:1 1 udp 2122260223 <ip> <port> typ host`, `t=0 0`, `m=video <peer_port>`, `c=IN IP4 0.0.0.0`, `i=DeviceString, DeviceName`.

Pułapka koloru: `video[0].chromaFormat` to 0 (4:2:0) / 1 (4:4:4) — nie `chroma_format_idc`. Zła wartość → termination `0x800E8605` przed pierwszym wideo.

## 5. Transport i media

- Dwa sockety UDP: **49005** Mjolnir SRTP (wideo) i **49006** ICE/DTLS/SCTP bundle (audio, mikrofon, RTCP, input). Peer 5004.
- Wideo: `AEAD_AES_256_GCM_8`, 32 B key z ANNOUNCE, salt = `format!("{key_id:024X}")` (12 B), 8 B tag. KDF RFC 3711, labels 0x00/0x02/0x03/0x05. Replay window 2048.
- Bundle audio: DTLS-SRTP `0x0001` AES128_CM_HMAC_SHA1_80, Opus PT **111**, RED PT **63**, 48 kHz, stereo. TOC `0xEC` = CELT-FB 5 ms.
- RTP extension GS: profil `0x4753`, 16 B, little-endian: `packet_word`(SPI bits 8..31), `frame_index`, `flags` (0x01 PIC, 0x02 EOF, 0x04 SOF), `ext[11]` (fec blocks), `fec_word`. SOF→EOF składa AU; payload to Annex-B.
- SCTP sids: 0/2/4/6/8/10/12/14; SID 6 = `control_channel_partially_reliable`, NACK v2 `0x0317`, IDR `0x0302`, RFI `0x0301`, frame-ack `0x0204` (102 B), QoS `0x0207` (52 B), keepalive `0x0200` (`00 02 04 00 00 00 00 00`, 3 s).
- FEC: Cauchy GF(2^8), polinom 0x11d — nie Vandermonde. OpenNOW nie rekonstruuje FEC (tylko odrzuca).
- Keepalive: kod Rust wysyła WS Ping co 2 s (u64 BE); README OpenNOW opisuje GET_PARAMETER — rozbieżność, kod jest wiążący. C11: GFN nigdy nie ponguje.

## 6. Twarde fakty z implementacji C11

- `ApolloNow` C11 **nie ma własnego stosu NVST** — `apollo_main.c` to kopia `knvstd_main.c` z czytaniem handoff.ini. Działający kod to `kncore` z KarnyNow.
- `aclean.c` (czysta próba) dotarła tylko do S1: WSS 101 + OPTIONS 200.
- Sukces C11: PLAY 200, 9096 datagramów SRTP, 740 AUs, 5526 pakietów audio (17-G3-SUKCES.md); run 28: 10 800/10 800 AUs; run 33: 13,6 min audio.
- Serwer zatrzymuje strumień ~10 s po braku feedbacku; przyczyny długich freeze'ów (60 min) nie udało się jednoznacznie ustalić — 8 hipotez odrzuconych.

## 6b. Dokładne reguły kreacji ICE/NATT (z C11 `knvstd_main.c:5861-5964`, `kn_rtsp.c:933-990`)

- **bundle user** = `ufrag_v1` (z `general.iceUsernameFragment`, fallback `iceUserNameFragmentV2`)
  + `general.serverBundlePort`, bez dwukropka.
- **STUN USERNAME** = `<remote_ufrag>:<local_ufrag>`, gdzie `remote_ufrag` to bundle user
  (dla pingVersion 6), a `local_ufrag` jest nasz z ANNOUNCE.
- **video/NATT USERNAME** = `<x-nv-ping-payload z SETUP>:<local_ufrag>`.
- Wiadomość STUN zawiera tylko `USERNAME` + opcjonalnie `USE_CANDIDATE`
  (brak PRIORITY / ICE-CONTROLLING w działającym kodzie C11).
- Integralność: HMAC-SHA1 kluczem jest `general.icePasswordV2`; FINGERPRINT = CRC32 ^ `0x5354554E`.
- Kadenacja: 3×STUN + 1×NATT co 20 ms przed DTLS, potem NATT co 100 ms;
  `USE_CANDIDATE` dopiero po prawdziwym ruchu przychodzącym.
- Cel: `connectionInfo` usage 17/2 (CloudMatch bundle peer), inaczej peer z SETUP.

## 7. Mapa plików do portu C++20

| C11 / Rust | Moduł C++20 | Status |
|---|---|---|
| `kn_net_mbedtls.c` / rustls | `src/tls/` | do zrobienia (mbedTLS 3.6.4 zbudowany) |
| `kn_ws.c` | `src/transport/ws_client.*` | do zrobienia |
| `kn_rtsp.c` | `src/rtsp/` | do zrobienia |
| `kn_cert.c`, `kn_dtls.c` | `src/crypto/`, `src/transport/dtls.*` | do zrobienia |
| `knsrtp.c`, `kn_gs.c` | `src/crypto/srtp.*`, `src/protocol/gs_extension.*` | do zrobienia |
| `kn_rx.c` | `src/depacketizer/`, `src/video/` | do zrobienia |
| `kn_arx.c`, `kn_opus.c` | `src/audio/` | do zrobienia |
| — | `src/core/json.*`, `src/diagnostics/*` | **GOTOWE, testy przechodzą** |
