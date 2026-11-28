# N3350 H.264 render/decode benchmark

A small Windows benchmark for a raw Annex-B H.264 stream (`.264`, `.h264`, `.avc`). It compares:

| Backend | Decoder | Presenter | Path |
|---|---|---|---|
| `sw` | FFmpeg software decoder | D3D11 | swscale to BGRA -> D3D11 texture -> shader -> `Present(0,0)` |
| `dxva2` | FFmpeg DXVA2 | D3D9Ex device from FFmpeg's DXVA2 device manager (strict `IDirect3DDevice9Ex` check) | DXVA2 `VideoProcessBlt` NV12 -> RGB backbuffer -> `Present(...,0)` |
| `d3d11va` | FFmpeg D3D11VA | Same D3D11 device as FFmpeg | NV12 Y/UV SRVs -> shader -> `Present(0,0)`; GPU-copy fallback when direct decoder SRVs fail |

The window is `WS_POPUP`, windowed/borderless (not exclusive fullscreen), not topmost. It is DPI-aware and uses physical client pixels. All paths preserve aspect ratio without crop: D3D11 clears the whole backbuffer to black before drawing into the fitted viewport; DXVA2 VideoProcessBlt uses the full TargetRect plus a smaller DstRect and AYUV black background for the bars. Window dimensions are read in physical pixels after per-monitor DPI awareness. VSync is disabled.

## Build

Requirements:

- Windows 10 19045, MinGW-w64 GCC with C++20 and CMake 3.20+.
- Your FFmpeg build must include `avformat`, `avcodec`, `avutil`, `swscale`, `CONFIG_DXVA2=1`, `CONFIG_D3D11VA=1`, and the corresponding public headers.
- DirectX headers/libraries from your MinGW-w64 toolchain/Windows SDK.

Edit `build_mingw.bat` if your FFmpeg paths differ, then run:

```bat
build_mingw.bat
```

If static FFmpeg dependencies differ, update `FFMPEG_EXTRA_LIBRARIES` or pass `-DFFMPEG_LIBRARIES="..."` and the extra libraries to CMake manually. FFmpeg's static dependency list depends on how that local build was configured.

## Run

With automatic file picker:

```bat
build\bin\n3350_h264_bench.exe
```

Run all three backends, once pinned to CPU 0 and once pinned to CPU 1, paced as 60 fps:

```bat
build\bin\n3350_h264_bench.exe --file "C:\captures\kobuz.264" --backend all --affinity both --pace 60 --log n3350_benchmark.log
```

Maximum decode/render throughput without real-time pacing:

```bat
build\bin\n3350_h264_bench.exe --file "C:\captures\kobuz.264" --backend all --affinity both --pace 0 --log n3350_unpaced.log
```

Only one backend/core:

```bat
n3350_h264_bench.exe --file capture.264 --backend d3d11va --affinity 1 --pace 60
```

Press **Esc** to stop. If a hardware backend cannot initialize or produces a non-hardware AVFrame format, the run is marked failed; it never silently changes to software while keeping the hardware backend label.

## What the log means

- `actual_fps`: decoded/presented frames divided by full measured wall time for that pass.
- `first_frame_receive+renderer_init+present_ms`: first-frame cost including one-time window renderer/shader/swapchain setup. It is reported separately.
- `steady_receive+render_ms`: p50/p95/p99 for `avcodec_receive_frame` plus presentation after the first frame. It is not a pure decoder-only metric; packet submission can also perform decode work.
- `present_interval_ms`: interval between successive present completions, with p50/p95/p99.
- `deadline_misses`: frames whose receive+render work completed after the next 60 Hz deadline. When `--pace 0`, this remains zero/not meaningful.
- `process_cpu_pct_one_core`: total CPU time consumed by all process threads divided by wall time, expressed as percent of one logical CPU. It can exceed 100% when more than one CPU is active.
- `process_cpu_pct_machine_total`: the same normalized to all logical processors reported by Windows. On this 2-thread N3350, 100% means both logical processors fully occupied; 50% means one full logical processor.
- `main_thread_cpu_pct_one_core`: only the benchmark/main thread, normalized to one CPU.
- `main_thread_cycles_per_frame`: `QueryThreadCycleTime` delta divided by output frames. It is a cycle count, not a nanosecond conversion; dynamic frequency means it should be compared only under similar power/thermal conditions.
- `GPU_engine_util_avg/max_sum_pct`: optional PDH `GPU Engine` utilization, summed across this process' `engtype_VideoDecode`, `engtype_VideoProcessing`, `engtype_3D`, and `engtype_Copy` instances. The log prints each engine class separately. Drivers that do not publish matching per-process instances will show `unavailable`; do not interpret a missing counter as zero GPU work.

`GetProcessTimes`/`GetThreadTimes` are used only for aggregate whole-pass CPU accounting, not per-frame percentiles. Per-frame wall timing and presentation intervals use QPC.

## Important interpretation / limits

1. Run the same `.264` file, power plan, screen resolution/refresh rate, and background workload for all passes. Keep the laptop on AC power and allow temperatures to stabilize. For repeatability, run the suite at least 3 times and compare medians of the pass-level metrics.
2. The default order is `core 0: SW, DXVA2, D3D11VA`, then `core 1: SW, DXVA2, D3D11VA`. Process affinity pins all threads in this process, not just the calling thread. FFmpeg is also constrained to one codec thread for a fair single-core comparison. Kernel/driver work scheduled outside the process is not guaranteed to follow that affinity.
3. The first decoded frame includes one-time renderer creation and is reported separately; p50/p95/p99 exclude it. The total pass CPU/frame and actual FPS still include this startup cost.
4. The DXVA2 pass requires FFmpeg to provide an actual `IDirect3DDevice9Ex`; FFmpeg itself attempts D3D9Ex and can fall back to classic D3D9. This benchmark refuses to count classic D3D9 as a DX9Ex result. DXVA2 `VideoProcessBlt` can also be unsupported for a particular driver/format combination even when DXVA2 decode itself works. Such failures are reported rather than silently falling back to an incomparable CPU conversion.
5. D3D11VA uses two NV12 plane SRVs (`R8_UNORM` Y and `R8G8_UNORM` UV). If the driver rejects direct SRVs, it tries a GPU-only array-slice copy to an app-owned NV12 texture. If both fail, the test is marked failed.
6. The D3D11/DXVA2 frame-retention queues hold AVFrame references until a GPU event query reports completion, so FFmpeg cannot recycle a decode surface while the renderer is still consuming it. This adds a conservative synchronization cost; use the numbers as a safe end-to-end baseline, not a theoretical minimum-latency result. Per-frame `steady_receive+render_ms` measures CPU/API submission time, not guaranteed GPU completion time; `actual_fps` is the full-pass wall-clock throughput. `process_cpu_ms_per_frame` includes the whole process CPU usage for the pass (demux, packet submission, receive, render, pacing-related spin and driver calls), divided by frames.
7. This project has not been compiled or run on your N3350/Intel driver from this environment. It is a Windows-specific starting benchmark; direct validation against your exact FFmpeg build and driver is required. Any compile/runtime issue should be treated as a build-port issue, not as evidence that a backend is slower.

## Source/API notes

- FFmpeg's `AVD3D11VADeviceContext` exposes the `ID3D11Device`, immediate context, and texture `BindFlags`; its frame descriptor stores the texture and array slice. `AVDXVA2DeviceContext` exposes the D3D9 device manager.
- DXVA2 Video Process Blt writes to a D3D9 surface and can target a swap chain; it performs video processing including scaling and color-space conversion.
- D3D11's NV12 plane SRV formats are `R8_UNORM` for Y and `R8G8_UNORM` for UV, not an SRV with `DXGI_FORMAT_NV12`.
