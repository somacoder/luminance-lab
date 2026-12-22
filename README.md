# D3D12 Luminance Lab

A C++17 rendering experiment with a measurable question: **does disabling the tone mapper leave every 10-bit pixel unchanged?** The interactive window and the offscreen test run the same HLSL through Direct3D 12.

![SDR rendering of three reflective spheres above RGB and gray reference patches](docs/studio-sdr.png)

*SDR preview from WARP, tone mapping on, black floor 0 nits. The PNG shows the SDR path, not what an HDR panel emits.*

## Build and run

Use x64 Windows 10 (1809 or newer) or Windows 11, CMake 3.21+, and Visual Studio 2022 with **Desktop development with C++** and a Windows SDK. No scene downloads or external shader compiler installation are needed.

```powershell
cmake -S . -B build -A x64
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --no-tests=error --verbose
.\build\Release\LuminanceLab.exe
```

Enable **Use HDR** in Windows Display settings for HDR10. The title shows the active output mode. Move the window between monitors to recheck it. Press **T** to toggle tone mapping, **Up/Down** to adjust the black floor (0 to 1 nit in 0.01-nit steps), and **Esc** to close. Press **1** for a GPU wait on every frame or **2** for the three-slot, fence-guarded upload ring. **3** deliberately reuses the same upload-buffer memory without its fence; this diagnostic mode is unsafe and is not included in performance comparisons. Press **F** to animate a four-color frame marker while comparing synchronization modes. Bypass ignores the black floor but still encodes the output for the display.

For a local graphics smoke test, run `.\build\Release\LuminanceLab.exe --smoke-test`. It creates a hidden window, presents a frame, resizes the swap chain and presents again in bypass. This checks DXGI calls, not panel calibration.

## Rendering path

- The [procedural scene](shaders/luminance.hlsl) is generated in linear Rec.709 RGB, in nits. The strips are 100-nit RGB primaries and eight neutral inputs: 0, 0.1, 1, 10, 100, 203, 400 and 1000 nits.
- The optional Reinhard variant scales channels together: `out = black + rgb * (peak - black) / (peak + max(rgb))`. The reference peak is 1000 nits for HDR and 100 for SDR. These are design targets, not measurements of the panel.
- The flip-discard swap chain uses `R10G10B10A2_UNORM`. With HDR active on the window's monitor and PQ presentation supported, the shader converts to linear BT.2020 and applies the inverse ST 2084 EOTF. Otherwise it uses gamma 2.2 Rec.709.
- The wait-per-frame path uses a Win32 event and waits for the signaled fence; registering `SetEventOnCompletion` alone does not wait. It reuses one command allocator and upload slot.
- The ring path rotates three command allocators, descriptors and 256-byte-aligned, persistently mapped upload buffers. Each slot is reused only after its own fence completes. One direct queue and flip-discard swap chain are shared by both modes.

## Regression test

[The test](tests/warp_image.cpp) explicitly selects the WARP software adapter. It needs neither a GPU nor an HDR display. It copies each 1120 x 630 render target to a readback buffer and skips row padding.

| Check | Acceptance criterion per output mode |
| --- | --- |
| Bypass vs. a separately compiled shader with no tone mapper | All 705,600 packed pixels match exactly, even with black set to 0.25 nits |
| Neutral steps, bypass and mapped | Each channel within one 10-bit code of independently calculated values; alpha opaque |
| RGB primaries, bypass | Same tolerance, checking the gamut conversion and channel order |

The bit comparison checks that the optional processing is inert. The reference shares scene generation and encoding, so the separate numeric probes also check the transfer functions. Neither test measures the light produced by a physical display.

The same WARP test renders and checks its image with the fenced upload ring. CI also runs a short headless WARP benchmark to exercise GPU timestamp queries, the ring and CSV output. Neither CI job treats software-renderer timings as hardware performance data.

**Why this resolution:** a 257 x 144 check passed, but at 1120 x 630 Microsoft WARP 1.0.23 produced `0xc891e47a` vs. `0xc891e07a` at `(440, 84)` in HDR bypass. Enabling `D3DCOMPILE_IEEE_STRICTNESS` eliminated the difference on the tested runtimes without adding a tolerance to the full-image comparison.

[Windows CI](.github/workflows/windows.yml) builds Release x64 and checks the SHA-256 of the pinned WARP NuGet package before running CTest. Local tests default to Windows' built-in WARP. To select the standalone runtime, configure with `-DWARP_DLL="C:\path\to\d3d10warp.dll"` and keep the DLL outside the executable directory.

## Frame-pacing benchmark

The benchmark warms each mode for 120 frames, then alternates the order of the wait and fenced-ring modes on each trial. The default is 600 measured frames per mode and three trials:

```powershell
.\build\Release\LuminanceLab.exe --benchmark 600 --repeats 3 --output out\sync.csv
python scripts\summarize_benchmark.py out\sync.csv
```

By default, the benchmark shows its window so PresentMon can capture the presents. `--headless` hides it for CI; `--adapter warp` selects WARP for functional smoke tests, not performance conclusions. To run just one mode for a separate capture, use `--sync wait` or `--sync ring`. The CSV records each trial's CPU frame duration (record, submit, any fence wait and `Present(0)`), time inside `Present`, and D3D12 GPU timestamps around the scene draw. GPU timings exclude presentation. The comparison uses a FIFO direct queue, a three-slot maximum ring and `Present(0, 0)`, not vsync. Keep HDR state, power mode, drivers, resolution and background load the same when comparing runs.

The summarizer reports the median, nearest-rank p99, slowest frame and a deterministic 95% bootstrap interval for each median. Its interval resamples frame observations, so it does not account for correlation between adjacent frames or replace independent repeated trials. Review both the raw per-frame CSVs and per-trial behavior.

### RTX 5090 laptop: first measured run

Three alternating trials, 600 measured frames per mode and 120 warm-up frames per mode; windowed HDR10 at 1104 x 661 with `Present(0, 0)`. Build: Release, Clang 23.1.8. GPU: NVIDIA GeForce RTX 5090 Laptop GPU, driver 32.0.16.2147. The per-frame observations are included in [the raw benchmark CSV](benchmarks/rtx-5090-laptop-hdr10.csv).

| Mode | CPU-frame median | 95% frame-bootstrap CI | CPU-frame p99 | Slowest CPU frame | GPU-draw median | Present-call median |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Wait every frame | 0.1232 ms | 0.1226-0.1241 ms | 1.3955 ms | 1.7451 ms | 0.0109 ms | 0.0339 ms |
| Fenced upload ring | 0.0648 ms | 0.0646-0.0649 ms | 1.0050 ms | 1.6622 ms | 0.0108 ms | 0.0259 ms |

In this run the ring lowered median CPU-frame time by 47.4% without a material difference in median GPU-draw time. CPU-frame p99 also fell; GPU-draw p99 rose from 0.0116 ms to 0.0131 ms, while the slowest CPU frame remained an outlier in both modes. These results describe this machine and run, not a general performance claim. The confidence interval is frame-bootstrap, not a run-level interval. **PresentMon data is not included yet:** ETW access on this Windows account was denied. The supplied, hash-pinned capture script explains how to rerun it with appropriate permission and does not change account privileges.

To collect actual per-present data, run the supplied PresentMon capture script:

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\scripts\run-presentmon-benchmark.ps1 -Frames 600 -Trials 3
```

The script downloads the official Intel PresentMon 2.6.1 CLI on first use and verifies its SHA-256 before caching it in your local tools folder. It captures wait and ring in separate, order-alternated trials, writes per-mode CSVs under the ignored `out\benchmarks` folder, and summarizes PresentMon's `MsBetweenPresents`, `MsInPresentAPI`, `MsGPUTime`, `MsGPUBusy` and display-latency fields where available. ETW capture requires an elevated console or membership in the Windows **Performance Log Users** group. If Windows denies trace-session access, the script stops; it does not elevate itself or change group membership. Run it only after arranging the required Windows permission. The D3D12 CPU and GPU timestamp benchmark works without ETW access.

## Development and references

AI assisted with the initial C++, shader, test and workflow. Checks included a hardware swap-chain smoke test, readback on both system and standalone WARP, and independent calculation of the expected patch values. All scene content is procedural.

- [Microsoft: DirectX with Advanced Color displays](https://learn.microsoft.com/en-us/windows/win32/direct3darticles/high-dynamic-range)
- [Intel PresentMon: console capture options and per-present metrics](https://github.com/GameTechDev/PresentMon/blob/main/README-ConsoleApplication.md)
- [ITU-R BT.2100: HDR television and the PQ transfer function](https://www.itu.int/rec/R-REC-BT.2100/en)
- [Reinhard et al.: Photographic Tone Reproduction for Digital Images](https://doi.org/10.1145/566570.566575)
