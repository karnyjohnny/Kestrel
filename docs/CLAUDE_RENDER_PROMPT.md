# Prompt dla Claude — optymalizacja toru dekod+prezentacja H.264 na N3350

## Sprzęt (zmierzony)
- CPU: Intel Celeron N3350 @ 1.10 GHz, **2 rdzenie / 2 wątki**, Apollo Lake (goldmont).
- GPU/iGPU: Intel HD Graphics 500, sterownik **31.0.101.2115**, Windows 10 19045.
- Ekran: **1920x1080 przy 150% skalowania DPI** (fizycznie FullHD).
- Brak dedykowanej karty. Budżet: 2 rdzenie, więc każdy ms CPU ma znaczenie.

## Cel
Zbudować **najszybszy możliwy klient C++20 strumienia GeForce NOW** (bez gotowego stosu WebRTC; własny mbedTLS + usrsctp + FFmpeg). Warstwa transportu już działa i jest udowodniona: PLAY 200, 7148/7148 pakietów SRTP uwierzytelnionych, 598 AU, 0 odrzuconych. Brakuje **najtańszego CPU toru dekod + wyświetlanie**:

- strumień: H.264 **1280x720 60 fps**, 8-bit 4:2:0, z rzeczywistego przechwytu GFN (`captures/auto_kobuz_fixed2/kobuz.264`, 598 pełnych klatek po parserze),
- okno: **borderless fullscreen** `WS_POPUP` na całym ekranie, NIE topmost,
- **letterboxing z zachowaniem proporcji** (czarne paski, nigdy crop; 1280x720 -> 1920x1080 to scale 1.5),
- `Present(0, DXGI_PRESENT(0))` / `D3DPRESENT_INTERVAL_IMMEDIATE` — `Present(1,0)`/vsync jest odrzucony, bo przy utracie focusu blokuje główną pętlę (dowód: `N3350Now/docs/REVERSE_ENGINEERING_BLUEPRINT.md:256`, `docs/research/fullscreen-and-input.md:19`).
- pomiar: CPU procesu na klatkę, czasy klatek p50/p95/p99, liczba spóźnień, rzeczywisty fps; `GetThreadTimes` ma rozdzielczość ~15.6 ms więc nie nadaje się do per-frame percentyli.

## Co już mam
- FFmpeg zbudowany lokalnie pod goldmont: `C:/Users/Laptop/Desktop/KarnyNow/ffmpeg/build_goldmont`, statyczny, **CONFIG_DXVA2=1 i CONFIG_D3D11VA=1**, włączone hwcontexty `hwcontext_dxva2.h` / `hwcontext_d3d11va.h`.
- Benchmark: `tools/bench_render/bench_render.cpp`, cel CMake `kobuz_render_bench`, trzy backendy: `sw`, `d3d11va`, `dxva2`.
- `sw` działa (dekod CPU + swscale + `UpdateSubresource` + quad D3D11), ale raportuje ~38 fps zamiast 60 — podejrzanie `Sleep(16.7 - wall)` zaokrągla w górę na Windows.
- `dxva2` jeszcze nieuruchomiony (plan: `av_hwdevice_ctx_create(DXVA2)` -> `devmgr->LockDevice` -> `IDirect3DDevice9Ex`, `frame->data[3]` = `IDirect3DSurface9*`, `StretchRect` na backbuffer z `ColorFill` na czarno).
- Offline dekod działa: `kobuz --decode-test kobuz.264` -> 597/598 klatek, 1280x720 yuv420p.

## Konkretny bloker (D3D11VA)
Używam `av_hwdevice_ctx_create(&hw, AV_HWDEVICE_TYPE_D3D11VA, ...)` i `ctx->get_format` zwracający `AV_PIX_FMT_D3D11`. `hwctx->BindFlags = D3D11_BIND_DECODER | D3D11_BIND_SHADER_RESOURCE` ustawione przed pierwszym dekodem.

Dekodowana klatka:
- `frame->format == AV_PIX_FMT_D3D11` (171),
- `frame->data[0]` = `ID3D11Texture2D*`,
- `frame->data[1]` = indeks arraya (np. 19),
- `ID3D11Texture2D::GetDesc`: `Format = DXGI_FORMAT_NV12 (103)`, `Width=1280`, `Height=720`, `ArraySize=20`, `BindFlags=0x208` (DECODER|SHADER_RESOURCE), `MiscFlags=0`.

Problem: `ID3D11Device::CreateShaderResourceView()` na tej teksturze zwraca **E_INVALIDARG (0x80070057)**. Próbowałem:
1. `D3D11_SRV_DIMENSION_TEXTURE2D` z `Format=NV12` i `UNKNOWN`,
2. `D3D11_SRV_DIMENSION_TEXTURE2DARRAY` z `FirstArraySlice=slice`, `ArraySize=1`, `MipLevels=1`, format `NV12` i `UNKNOWN`.

Próba obejścia: `CopySubresourceRegion()` z slice'a dekodera do własnej tekstury NV12 (`ArraySize=1`, `BindFlags=SHADER_RESOURCE`) i SRV na niej — również daje 0 klatek; dopiero dodałem printy HRESULT z `CreateTexture2D`/`CreateSRV`, wynik nieznany. Włączenie debug layer przez `av_dict_set(&opts,"debug","1")` nie działa na tym sterowniku (`Failed to create Direct3D device 887a002d`).

## Czego oczekuję
1. **Wyjaśnij, dlaczego SRV z tekstury D3D11VA zwraca E_INVALIDARG** i podaj działający wzorzec kodu C++ (wraz z poprawnym `D3D11_SHADER_RESOURCE_VIEW_DESC` dla NV12 array texture i sposobem pobrania slice z `AVFrame`). Jeśli SRV z dekodera jest niemożliwy, podaj najtańszą alternatywę: `ID3D11VideoContext::VideoProcessorBlt` bezpośrednio na backbuffer swap chaina (zero-copy) albo `CopySubresourceRegion` GPU->GPU — z kompletnym kodem.
2. Porównaj na tym sprzęcie **DXVA2/D3D9Ex vs D3D11VA vs software** pod kątem CPU i latencji. Która ścieżka jest realnie najszybsza na HD Graphics 500 / N3350? Uwzględnij, że D3D9Ex ma Starszego sterownika ale mniejszy overhead, a D3D11VA ma lepsze sterowanie. Podaj uzasadnienie oparte na faktach, nie ogólnikach.
3. Jak poprawnie taktować 60 fps na Windows bez vsync (`Present(0,0)`) — `Sleep` jest zbyt ziarnisty; zaproponuj `WaitableTimer` / `QueryPerformanceCounter` + `NtDelayExecution` albo `CreateWaitableTimerEx` z HIGH-RES i podaj kod.
4. Jak mierzyć CPU wiarygodnie na 2-rdzeniowym N3350 (proces vs wątek, `GetProcessTimes`, `QueryThreadCycleTime`, PDH `GPU Engine`) i jak interpretować wynik (np. "16% jednego rdzenia" vs "% całości").
5. Jak zrobić **letterbox bez crop** w DX11 i DX9 (Clear na czarno + viewport/StretchRect), częściowo już zrobione — sprawdź poprawność.
6. Podaj kompletny, minimalny, działający szkielet C++20 dla każdego z trzech backendów z pomiarem i prezentacją w borderless fullscreen, gotowy do wklejenia do `tools/bench_render/bench_render.cpp`.

Odpowiadaj w języku polskim, z kodem C++ i konkretnymi wywołaniami API. Nie zgaduj — jeśli coś wymaga eksperymentu, zaproponuj eksperyment z konkretnym kodem i tym, co ma zostać zmierzone.
