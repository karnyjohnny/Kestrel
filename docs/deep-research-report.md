# 1. Dlaczego SRV z dekodera D3D11VA zwraca E_INVALIDARG? Kod i obejścia

Texura NV12 z dekodera D3D11VA jest *planarna* (Y+UV) i nie może być bezpośrednio wystawiona jako single SRV w formacie NV12. Direct3D 11 wymaga, by do shaderów NV12 wystawić osobne widoki luminancji (Y) i chrominancji (UV) w formatach `DXGI_FORMAT_R8_UNORM` i `DXGI_FORMAT_R8G8_UNORM`. Przy tworzeniu `D3D11_SHADER_RESOURCE_VIEW_DESC` **Format=DXGI_FORMAT_NV12** lub DXGI_FORMAT_UNKNOWN zwróci E_INVALIDARG, bo NV12 nie jest akceptowanym formatem widoku. Zamiast tego robimy tak:

```cpp
// Załóżmy ID3D11Texture2D* tex = frame->data[0] i UINT slice = frame->data[1].
D3D11_SHADER_RESOURCE_VIEW_DESC lumaDesc = {};
lumaDesc.Format = DXGI_FORMAT_R8_UNORM;                 // tylko kanał Y
if (texDesc.ArraySize > 1) { 
    lumaDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
    lumaDesc.Texture2DArray.MostDetailedMip = 0;
    lumaDesc.Texture2DArray.MipLevels = 1;
    lumaDesc.Texture2DArray.FirstArraySlice = slice;
    lumaDesc.Texture2DArray.ArraySize = 1;
} else {
    lumaDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    lumaDesc.Texture2D.MostDetailedMip = 0;
    lumaDesc.Texture2D.MipLevels = 1;
}
hr = device->CreateShaderResourceView(tex, &lumaDesc, &srvLuma);

// analogicznie dla chrominancji UV (dwukanałowej)
D3D11_SHADER_RESOURCE_VIEW_DESC chromaDesc = {};
chromaDesc.Format = DXGI_FORMAT_R8G8_UNORM;             // kanały U i V
chromaDesc.ViewDimension = lumaDesc.ViewDimension;
if (texDesc.ArraySize > 1) {
    chromaDesc.Texture2DArray.MipLevels = 1;
    chromaDesc.Texture2DArray.MostDetailedMip = 0;
    chromaDesc.Texture2DArray.FirstArraySlice = slice;
    chromaDesc.Texture2DArray.ArraySize = 1;
} else {
    chromaDesc.Texture2D.MipLevels = 1;
    chromaDesc.Texture2D.MostDetailedMip = 0;
}
hr = device->CreateShaderResourceView(tex, &chromaDesc, &srvChroma);
```

Jak widać, dla pojedynczej warstwy (ArraySize=1) używamy `TEXTURE2D`, a dla tekstury z wieloma warstwami `TEXTURE2DARRAY` ustawiając `FirstArraySlice`=index warstwy i `ArraySize=1` (unikać COPY). W końcu `FORMAT=R8_UNORM` (lub `R8_UINT`) dla luma i `R8G8_UNORM` dla chroma zgodnie z dokumentacją. Taki kod tworzy dwa SRV („oddzielone” widoki Y i UV), co pozwala shaderom na konwersję NV12→RGB.

**Alternatywy (zero-copy lub GPU-kopia)**: Jeśli brak jest wsparcia SRV bezpośrednio na teksturze dekodera (np. brak flagi BIND_SHADER_RESOURCE albo sterownik zwraca błąd), można zastosować:
- **Kopia GPU→GPU**: stworzyć własną teksturę NV12 z `D3D11_BIND_SHADER_RESOURCE` (ArraySize=1) i skopiować z dekodera odpowiednią warstwę:
    ```cpp
    UINT srcSub = D3D11CalcSubresource(0, slice, 1);
    deviceContext->CopySubresourceRegion(intermediateNV12, 0, 0,0,0, decoderTex, srcSub, nullptr);
    ``` 
  Potem na tej nowej teksturze tworzymy SRV jak wyżej. To eliminuje mapowanie przez CPU. Należy upewnić się, że `intermediateNV12` używa formatu `DXGI_FORMAT_NV12` i BIND_SHADER_RESOURCE.

- **VideoProcessorBlt (D3D11)**: Użyć ID3D11VideoDevice/ID3D11VideoContext do konwersji NV12→RGB. Przykład z wykorzystaniem *Video Processor* (kod przykładowo z SO):
    ```cpp
    // Załóżmy: device->QueryInterface(&videoDevice), utworzony videoProcessorEnumerator i videoProcessor (omitted).
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC ivDesc = {0};
    ivDesc.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    ivDesc.Texture2D.ArraySlice = slice;
    ivDesc.Texture2D.MipSlice = 0;
    videoDevice->CreateVideoProcessorInputView(decoderTex, videoEnum, &ivDesc, &videoProcInputView);

    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ovDesc = { D3D11_VPOV_DIMENSION_TEXTURE2D };
    ovDesc.Texture2D.MipSlice = 0;
    videoDevice->CreateVideoProcessorOutputView(backbufferRT, videoEnum, &ovDesc, &videoProcOutputView);

    D3D11_VIDEO_PROCESSOR_STREAM stream = {};
    stream.Enable = TRUE;
    stream.pInputSurface = videoProcInputView;
    videoContext->VideoProcessorBlt(videoProcessor, videoProcOutputView, 0, 1, &stream);
    ```
  Tutaj `decoderTex` to `ID3D11Texture2D*` NV12 z dekodera, a `backbufferRT` to *render target* swapchaina (z BIND_RENDER_TARGET). Po `VideoProcessorBlt` GPU wykona konwersję i narysuje obraz. 

**Synchronizacja**: W obu metodach należy dbać o to, by dane z `AVFrame` pozostały ważne aż do zużycia przez GPU. Można albo skopiować obraz do własnych zasobów natychmiast, albo użyć zapytań/fence (ID3D11Query z D3D11_QUERY_EVENT albo IDirect3DQuery9 z D3DISSUE_END) i czekać na zakończenie GPU przed zwolnieniem ramki. Używanie *Immediate Context* i `Flush`/`Wait` też wymusza ukończenie operacji zanim przejdziemy dalej. Bez tego rdzeń GPU mógłby korzystać z tekstury już zwolnionej przez FFmpeg, co prowadzi do błędów.

# 2. DXVA2/D3D9Ex vs D3D11VA vs oprogramowanie na Apollo Lake (HD500)

**Wydajność HW vs SW:** Na układach Intel Apollo Lake (Goldmont, GPU Gen9 z HD Graphics 500) sprzętowe dekodowanie H.264 720p60 powinno niemal zwolnić CPU – praktyczne testy w MPC-HC czy DXVA2 pokazują bardzo niskie zużycie CPU (pojawia się głównie GPU przy 100% dekodera), podczas gdy dekodowanie programowe (FFmpeg sw) na Dwa rdzenie N3350 na ~1.1GHz ledwo daje ~30–40 fps (obserwacja w treści bench_render). To potwierdza, że HW dekoder znacznie odciąża CPU, co jest kluczowe na budżetowym procesorze. 

**DXVA2 (D3D9Ex) vs D3D11VA:** W teorii oba korzystają z tego samego hardware’u H.264 – różnią się interfejsem sterownika. Z doświadczeń użytkowników i testów wynika, że DXVA2 (pod Direct3D9Ex) bywa szybszy na Intelu niż D3D11VA, prawdopodobnie z powodu mniejszych overhead’ów sterownika. Przykładowo, na Core i7/UHD630 D3D11VA osiągało <100 fps, a DXVA2 ~400+ fps przy dekodowaniu 1080p. Owszem, te wyniki dotyczą mocniejszego GPU, ale sugerują, że opóźnienia sterownika D3D11 mogą dać większy overhead. 

**Zalety/Dog**: D3D11VA lepiej integruje się z nowoczesnym pipeline (zero-copy do D3D11), ale może narzucać mapowanie i kopiowanie (np. Map vs LockRect). DXVA2 jest starszy, ale sprawdzony i często domyślnie szybki na Intelu. Jednak na Windows 10/HD500 oba są wspierane. 

**Oprogramowanie:** Dekodowanie CPU 720p60 na N3350 zwykle nie osiągnie 60 fps (brak hybrydy AVX/Neon). Jeśli osiągnięto ~38 fps w teście, to nadal duże obciążenie CPU. Przy 60 fps warunkach i dwóch wątkach, silny wakup/śpisz loop użyty (`Sleep(16-wall)`) jest nieprecyzyjny i dodaje opóźnienia.

**Rekomendacje:** Najprawdopodobniej najlepsza będzie ścieżka D3D11VA (najlepsza współpraca z D3D11, łatwość użycia NV12 jako SRV), ale sprawdzić warto DXVA2 – może być szybszy w praktyce na tym CPU. Należy przeprowadzić pomiary: np. odpalić test bench z każdą metodą i zmierzyć (np. QueryProcessCycleTime przed/po, liczniki klatek, percentyle opóźnień). Upewnić się, że poszczególne ścieżki są odpowiednio skonfigurowane i używają bezpośredniego dostępu GPU (czyli nie wymuszają copy-back CPU). D3D9Ex jest prostsze, ale ograniczone do Windows 7+/9_3; D3D11VA wymaga Win8+ (na szczęście Win10 jest OK). Na pewno unikać trybu „sw-lback” (kopiowania klatek do CPU) dla zmniejszenia opóźnień.

# 3. Taktowanie 60 fps bez vsync: timery wysokiej rozdzielczości

Standardowy `Sleep()` jest za mało precyzyjny (~10–15 ms rozdzielczości z systemu 15.6 ms), więc aby osiągać stabilne 60 Hz (~16.66 ms klatka) można użyć timerów wysokiej rozdzielczości. Zalecane podejścia:

- **WaitableTimerEx z HIGH_RES:** Win10 (version >= 1803) wprowadziło flagę `CREATE_WAITABLE_TIMER_HIGH_RESOLUTION` w `CreateWaitableTimerEx` (dostępne w nagłówku synchapi.h). Przykład:
    ```cpp
    HANDLE hTimer = CreateWaitableTimerEx(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    while(running) {
        // policz następny czas prezentacji
        LARGE_INTEGER dueTime;
        dueTime.QuadPart = -(LONGLONG)(target_ms * 10000); // negative = relative, w jednostkach 100ns
        SetWaitableTimerEx(hTimer, &dueTime, 0, NULL, NULL, 0);
        WaitForSingleObject(hTimer, INFINITE);
        // tu Present(0,0) i render kolejnej klatki
    }
    ```
  Dzięki `CREATE_WAITABLE_TIMER_HIGH_RESOLUTION` drastycznie poprawia się dokładność okresu (do ~0.5 ms lub lepiej) w porównaniu do zwykłego `Sleep(1)`. Dokumentacja MS: „stosuj wysoką rozdzielczość, gdy wymagany jest czas rzędu kilku milisekund”.

- **QueryPerformanceCounter + pętla:** Mierzyć czas z QPC (wysoka rozdzielczość <1µs), a potem czekać: najpierw `Sleep(1)` lub `Sleep(0)` na minimalny odstęp, potem ewentualnie `while(QueryPerformanceCounter()<nxt)` w pętli (busy-wait), by uzyskać precyzyjne 16.66 ms. Wada: może marnować CPU w krótkim spin-wait, ale daje najwyższą dokładność.

- **NtDelayExecution:** Metoda z użyciem ntdll (NTAPI) pozwala spać z precyzją dodatnią (także w 100ns). Nie jest oficjalnie wspierana, ale rzadko potrzebna przy wyżej opisanych.

# 4. Wiarygodne pomiary CPU

Standardowe `GetProcessTimes` czy `GetThreadTimes` mają niską rozdzielczość (~15.6 ms) i nie nadają się do pomiarów pojedynczych klatek czy percentyli. Zamiast tego:

- **QueryThreadCycleTime** (Win Vista+): Zwraca liczbę cykli CPU zużytych przez konkretny wątek. Można wywołać przed i po obliczeniu klatki. Znając częstotliwość zegara (np. `QueryPerformanceFrequency` + `QueryPerformanceCounter` lub inną metodą odczytu TSC), przeliczyć cykle na czas (μs). Daje to dokładność pojedynczych cykli, więc bardzo precyzyjny czas CPU spędzony na wątku.

- **QueryProcessCycleTime** (Win Vista+): Zwraca sumę cykli wszystkich wątków procesu. Pozwala ocenić całkowite użycie CPU procesu na klatkę. Różnicując przed/po klatce, dostaniemy cykle procesora na klatkę.

- **QueryPerformanceCounter**: Użyj QPC jako stopera do zmierzenia czasu ściany, a QueryThread/ProcessCycleTime dla CPU. Daje nam p50/p95/p99 opóźnienia w ms (ściany) oraz ułamek CPU. 

- **Interpreting Results**: Na dwurdzeniowym N3350 „100%” CPU procesu oznacza max 2 rdzenie (200% przy pomiarach Windows jako sumaryczne procenty CPU). Jeśli wątek utylizuje całą jedną jednostkę (czyli ~50% „procesu” w systemie 2-rdzeniowym) to wynosi to ~100% *jednego* rdzenia, czyli ~50% total CPU. Zwykle raportuje się „% jednego rdzenia” lub procent wszystkich rdzeni. Przykład: 16% jednego rdzenia to ~8% CPU „ogółem” na 2-rdzeniowym systemie.

- **GPU Engine Counters**: Dodatkowo można użyć licznika „GPU Engine” przez PDH/PerfMon, by zmierzyć obciążenie i czas pracy GPU dekodera. Jednak Intel HD500 ma zazwyczaj niski udział GPU (liczymy głównie na CPU). Dla naszych potrzeb CPU wystarczy.

# 5. Letterbox bez crop w DX11 i DX9

Aby zachować proporcje i wypełnić czarnymi paskami (letterbox), można np. **wyczyścić cały backbuffer czarnym kolorem**, a następnie rysować obraz w ograniczonym obszarze:

- **DX11:**  
  ```cpp
  // Clear czarny
  float black[4] = {0,0,0,1};
  context->ClearRenderTargetView(rtv, black);

  // Oblicz skalę i viewport
  float srcW = 1280.0f, srcH = 720.0f;
  float dstW = 1920.0f, dstH = 1080.0f;
  float scale = min(dstW/srcW, dstH/srcH); // np. 1.5
  float w = srcW * scale;
  float h = srcH * scale;
  D3D11_VIEWPORT vp = {};
  vp.Width = w;
  vp.Height = h;
  vp.TopLeftX = (dstW - w) / 2;
  vp.TopLeftY = (dstH - h) / 2;
  vp.MinDepth = 0.0f; vp.MaxDepth = 1.0f;
  context->RSSetViewports(1, &vp);

  // Teraz narysuj quad/SRV (np. w pixel shaderze próbkujemy NV12->RGB).
  ```
  Taki viewport (centrowany) pozostawia paski w czystym kolorze (tu czarnym). Alternatywnie można użyć scissora albo geometrycznie ustawić quad w prostokącie.

- **DX9 (D3D9Ex) z DXVA2:**  
  ```cpp
  // Wyczyść na czarno
  pDevice9->ColorFill(backBufferSurface, NULL, D3DCOLOR_XRGB(0,0,0));

  // Oblicz rectangles
  float srcW=1280, srcH=720;
  float dstW=1920, dstH=1080;
  float scale = min(dstW/srcW, dstH/srcH);
  int w = (int)(srcW*scale), h = (int)(srcH*scale);
  RECT srcRect = {0,0,(LONG)srcW,(LONG)srcH};
  RECT dstRect = {(LONG)((dstW-w)/2),(LONG)((dstH-h)/2),
                  (LONG)((dstW+w)/2),(LONG)((dstH+h)/2)};

  // Skopiuj NV12 surface do backbuffer z zachowaniem ramek
  pDevice9->StretchRect(decoderSurface, &srcRect, backBufferSurface, &dstRect, D3DTEXF_POINT);
  ```
  Tu `decoderSurface` to `IDirect3DSurface9*` z dekodera. `StretchRect` automatycznie skaluje obraz w `dstRect`. Czarny surround zapewnia fill.

Te metody gwarantują pełną skalę z zachowaniem proporcji (przykładowo 1280x720 → 1920x1080 jest dokładnym przycięciem 1.5×, ale w ogólności masz czarne pasy).

# 6. Przykładowy szkielet C++20 (DW Windows, Borderless Fullscreen)

**Wspólny szkielet:** Każda wersja (SW, DXVA2, D3D11VA) wymaga ustawienia okna (`CreateWindowEx` z `WS_POPUP` na pełnym ekranie, nie-topmost) i tworzenia kontekstu Direct3D. Poniżej minimalne pseudokody:

- **SW Decode (software FFmpeg + D3D11):**  
  ```cpp
  // Inicjalizacja D3D11
  D3D_FEATURE_LEVEL fl; 
  D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, NULL, 0,
                    nullptr, 0, D3D11_SDK_VERSION, &device, &fl, &context);
  // SwapChain z WS_POPUP window, D3D11_USAGE_DEFAULT, B8G8R8A8_UNORM, itp.
  // Tekstura docelowa (RTV) i SRV quad (np. prosty VS+PS).

  // FFmpeg: avcodec_open itp. (SW hwaccel off).
  AVPacket pkt;
  while(stream->popPacket(&pkt)) {
      avcodec_send_packet(codecCtx, &pkt);
      while(avcodec_receive_frame(codecCtx, frame) == 0) {
          // Konwersja YUV->RGBA (np. sws_scale) do tempRGB
          // Update tekstury GPU:
          D3D11_MAPPED_SUBRESOURCE msr;
          context->Map(rgbaTexture, 0, D3D11_MAP_WRITE_DISCARD, 0, &msr);
          CopyFrameToTexture(msr.pData, tempRGB);
          context->Unmap(rgbaTexture, 0);
          // Render quad: Clear(black), SetViewport(do letterbox), DrawQuad z rgbaTexture
          context->OMSetRenderTargets(1, &rtv, NULL);
          context->ClearRenderTargetView(rtv, black);
          context->RSSetViewports(1, &viewport);
          context->PSSetShaderResource(0, rgbaSRV);
          context->Draw(6,0);
          swapChain->Present(0, 0);
      }
  }
  ``` 
  Tutaj pomiary CPU można robić przed `Draw` i po `Present`.

- **DXVA2 (D3D9Ex):**  
  ```cpp
  // Inicjalizacja D3D9Ex i DXVA2: 
  Direct3DCreate9Ex(D3D_SDK_VERSION, &d3d9ex);
  d3d9ex->CreateDeviceEx(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, hwnd,
                         D3DCREATE_SOFTWARE_VERTEXPROCESSING, &pp, NULL, &device9);
  // Uzyskaj backbuffer Surface, utwórz sampler lub sprite do wyświetlania.
  
  // FFmpeg: av_hwdevice_ctx_create(&hwCtx, D3D11VA / DXVA2? Tu DXVA2: 
  // av_hwdevice_ctx_create(DXVA2), avcodec_open2().
  // Podczas dekodowania:
  AVFrame* frame;
  avcodec_receive_frame(codecCtx, frame);
  // frame->data[3] to IDirect3DSurface9* NV12
  IDirect3DSurface9* srcSurf = (IDirect3DSurface9*)frame->data[3];
  // Clear czarny:
  device9->ColorFill(backbufferSurface, NULL, 0xFF000000);
  // Oblicz destRect jak wyżej:
  device9->StretchRect(srcSurf, &srcRect, backbufferSurface, &dstRect, D3DTEXF_NONE);
  device9->Present(NULL, NULL, NULL, NULL);
  ```
  Tutaj najważniejsze to użycie `Frame->data[3]` i `StretchRect`. Należy upewnić się, że `IDirect3DDeviceManager9` w FFmpeg został skonfigurowany (przy DXVA2/D3D9).

- **D3D11VA (FFmpeg + D3D11):**  
  ```cpp
  // Inicjalizacja D3D11 (jak w SW).
  // FFmpeg: av_hwdevice_ctx_create(&hwCtx, AV_HWDEVICE_TYPE_D3D11VA, ...),
  // avcodec_open2 z hwaccel, av_hwframe_ctx, itp.
  // W pętli dekodowania:
  AVFrame* frame;
  avcodec_receive_frame(codecCtx, frame);
  ID3D11Texture2D* texDX = (ID3D11Texture2D*)frame->data[0];
  UINT slice = frame->data[1];
  // Jeśli umożliwiono bezpośrednie SRV na texDX, możemy zrobić VideoProcessor (jak powyżej).
  // Przykład (z VideoProcessor):
  D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC ivd = {};
  ivd.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
  ivd.Texture2D.ArraySlice = slice;
  ivd.Texture2D.MipSlice = 0;
  videoDevice->CreateVideoProcessorInputView(texDX, videoEnum, &ivd, &vpInputView);
  D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ovd = {D3D11_VPOV_DIMENSION_TEXTURE2D};
  ovd.Texture2D.MipSlice = 0;
  videoDevice->CreateVideoProcessorOutputView(backbufferRT, videoEnum, &ovd, &vpOutputView);
  D3D11_VIDEO_PROCESSOR_STREAM stream = {};
  stream.Enable = TRUE;
  stream.pInputSurface = vpInputView;
  videoContext->VideoProcessorBlt(videoProcessor, vpOutputView, 0, 1, &stream);
  swapChain->Present(0,0);
  ```
  Alternatywnie (jeśli SRV nie działa), użyć `CopySubresourceRegion` z D3D11 zamiast VPBlt (kopiowanie slice do własnej NV12, a potem np. quad). 

Weź pod uwagę, że powyższe szkielety trzeba dostosować do własnych struktur (np. `tools/bench_render/bench_render.cpp`). W kodzie powyżej pominięto sprawdzanie błędów i konfigurację DirectX/FFmpeg szczegółowo. Powyższe fragmenty demonstrują koncepcje: ustawienie tonacji czarnego tła, obliczenie wzmocnienia/viewport do zachowania proporcji, oraz pokazują wywołania DXVA2/D3D11VA zgodnie z dokumentacją. Aby naprawdę sprawdzić wydajność i poprawność, proponuję w tych szkieletach mierzyć czas CPU (QueryProcessCycleTime, QPC) i liczbę opóźnień dla p50/p95/p99 ramki.

**Źródła:** Podstawowe techniki opierają się na dokumentacji Microsoft (DXGI_FORMAT NV12, API CreateWaitableTimerEx, QueryPerformanceCounter) oraz przykładach z forów/StackOverflow (tworzenie SRV NV12, VideoProcessorBlt, dyskusja wydajności). Bez dostępu do pełnych plików `kobuz.264` i `bench_render.cpp` nie mogę zapewnić „kompilacji drop-in”, ale powyższe snippet’y stanowią minimalne wzorce do implementacji i testów.