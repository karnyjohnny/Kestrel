# Benchmark dekod + prezentacja H.264 — N3350 / HD Graphics 500

## Lokalizacja

**Działający benchmark:** `tests/n3350_h264_bench/` (build: `build_mingw.bat`,
bin: `build/bin/n3350_h264_bench.exe`). Wszystkie trzy backendy zostały
**potwierdzone wizualnie** — w oknie widać strumień z Endfield.

Stary `tools/bench_render/` (kobuz_render_bench) **nie jest wiarygodny** —
dla `sw` i `d3d11va` raportował „klatki wysłane", ale ekran był czarny.
Jego liczby zostały wycofane.

## Sprzęt i warunki

- CPU: Intel Celeron **N3350**, 2 rdzenie / 2 wątki, 1,10 GHz (goldmont).
- iGPU: Intel **HD Graphics 500**, sterownik 31.0.101.2115, Win10 19045.
- Ekran: **1920×1080 przy 150% DPI** (`dpi=144` w logu, client px 1920×1080).
- Okno: `WS_POPUP` borderless, nie topmost; DPI-aware; letterbox bez crop.
- `Present(0,0)` / `D3DPRESENT_INTERVAL_IMMEDIATE`; timer wysokiej rozdzielczości
  (`timer_high_resolution=yes`).
- Plik: `captures/auto_kobuz_fixed2/kobuz.264` — 598 klatek 1280×720 60 fps
  z prawdziwego GFN. Jedna uszkodzona AU jest pomijana (nie przerywa biegu).

## Wyniki (potwierdzone wizualnie, `affinity=all`, `pace=60`)

| backend | klatki | fps | CPU procesu/klatkę | % jednego rdzenia | spóźnienia | first frame |
|---|---|---|---|---|---|---|
| `sw` (FFmpeg CPU + swscale + D3D11) | 598 | 60,00 | **5,957 ms** | 35,7% | 87 | 511,9 ms |
| `dxva2` (DXVA2 + D3D9Ex `VideoProcessBlt`) | 598 | 59,88 | **1,202 ms** | 7,2% | 8 | 42,9 ms |
| `d3d11va` (D3D11VA + bezpośrednie SRV Y/UV) | 598 | 59,86 | **0,392 ms** | 2,3% | 16 | 60,0 ms |

Czasy `steady_receive+render_ms` (p50/p95/p99):
- `sw`: 3,075 / 3,455 / 3,874 ms,
- `dxva2`: 7,731 / 8,121 / 8,528 ms,
- `d3d11va`: 6,307 / 6,750 / 7,324 ms.

GPU (PDH, suma na proces):
- `dxva2`: VideoDecode 7,1%, VideoProcessing 17,6%, 3D 17,6%,
- `d3d11va`: VideoDecode 7,2%, 3D 26,5%, Copy 0%,
- `sw`: liczniki niedostępne dla tego PID.

Logi: `tests/n3350_h264_bench/captures/n3350_{sw,dxva2,d3d11va}.log`.

## Wniosek

**D3D11VA z bezpośrednimi planarnymi SRV jest najlepszy dla tego laptopa:**
0,392 ms CPU/klatkę to ~3× mniej niż DXVA2 i ~15× mniej niż software.
Zostawia ~98% jednego rdzenia dla transportu, audio i inputu.

DXVA2 ma mniej spóźnień (8 vs 16), ale 3× większe CPU i dodatkowy
`VideoProcessing` na GPU. Jest sensownym fallbackiem, gdy sterownik
odmawia SRV z tekstury dekodera.

`sw` odpada na N3350 — 35,7% rdzenia tylko na dekod/prezentację.

## Kluczowe poprawki, które umożliwiły działanie

1. **Build**: `wmain` wymaga `-municode -mconsole` w MinGW (inaczej
   `undefined reference to WinMain`) — poprawione w `CMakeLists.txt`.
2. **Odporność na uszkodzoną AU**: `avcodec_send_packet` zwraca błąd dla
   jednego pakietu — benchmark pomija go zamiast kończyć bieg
   (`RESULT=FAILED`). Dzięki temu wszystkie backendy dochodzą do 598 klatek.
3. **D3D11VA SRV**: NV12 nie działa jako jeden SRV `DXGI_FORMAT_NV12` —
   trzeba dwa: luma `R8_UNORM`, chroma `R8G8_UNORM`, oba
   `D3D11_SRV_DIMENSION_TEXTURE2DARRAY` z `FirstArraySlice = frame->data[1]`.
4. **`AVFrame.data[0]`** dla `AV_PIX_FMT_D3D11` to `ID3D11Texture2D*`,
   nie `ID3D11VideoDecoderOutputView*` — mylenie crashuje proces.
5. `AVD3D11VADeviceContext.BindFlags |= D3D11_BIND_SHADER_RESOURCE`.
6. **Present(1,0) odrzucony** — focus-freeze
   (`N3350Now/docs/REVERSE_ENGINEERING_BLUEPRINT.md:256`).
7. **`Sleep` zastąpiony waitable timerem wysokiej rozdzielczości** —
   zwykły `Sleep` dawał ~37 fps zamiast 60.

## Powtórzenie

```bat
cd tests\n3350_h264_bench
build_mingw.bat
build\bin\n3350_h264_bench.exe --file C:\Users\Laptop\Desktop\Kestrel\captures\auto_kobuz_fixed2\kobuz.264 --backend all --affinity both --pace 60 --log captures\full.log
```

ESC zamyka okno. `--pace 0` daje pomiar maksymalnej przepustowości bez taktowania.
