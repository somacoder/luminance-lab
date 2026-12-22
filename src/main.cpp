#include "renderer.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace {
using lab::check;
using lab::ComPtr;

constexpr auto hdrSpace = DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
constexpr auto sdrSpace = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;

void checkWin32(bool success, const char* operation) {
    if (!success) {
        throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), operation);
    }
}

struct Controls {
    bool redraw = true;
    bool toneMap = true;
    bool animate = false;
    int blackSteps = 0;
    std::uint32_t frame = 0;
    lab::SyncMode sync = lab::SyncMode::waitEachFrame;
};

LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM key, LPARAM data) {
    if (message == WM_NCCREATE) {
        const auto create = reinterpret_cast<CREATESTRUCT*>(data);
        SetWindowLongPtr(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    auto* controls = reinterpret_cast<Controls*>(GetWindowLongPtr(window, GWLP_USERDATA));
    if (controls) {
        switch (message) {
        case WM_SIZE:
        case WM_MOVE:
        case WM_DISPLAYCHANGE:
        case WM_SETTINGCHANGE:
            // Broadcast display updates can arrive while GetMessage is still waiting.
            InvalidateRect(window, nullptr, FALSE);
            break;
        case WM_TIMER:
            if (controls->animate) controls->redraw = true;
            return 0;
        case WM_PAINT:
            controls->redraw = true;
            break;
        case WM_KEYDOWN:
            switch (key) {
            case VK_ESCAPE: DestroyWindow(window); return 0;
            case 'T':
                if ((data & (1L << 30)) == 0) controls->toneMap = !controls->toneMap;
                break;
            case '1': controls->sync = lab::SyncMode::waitEachFrame; break;
            case '2': controls->sync = lab::SyncMode::fencedRing; break;
            case '3': controls->sync = lab::SyncMode::unsafeSharedBuffer; break;
            case 'F': controls->animate = !controls->animate; break;
            case VK_UP: controls->blackSteps = std::min(100, controls->blackSteps + 1); break;
            case VK_DOWN: controls->blackSteps = std::max(0, controls->blackSteps - 1); break;
            default: return DefWindowProc(window, message, key, data);
            }
            controls->redraw = true;
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        }
    }
    return DefWindowProc(window, message, key, data);
}

bool hdrActive(IDXGIFactory4* factory, HWND window) {
    const HMONITOR monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
    for (UINT i = 0; ; ++i) {
        ComPtr<IDXGIAdapter1> adapter;
        const HRESULT next = factory->EnumAdapters1(i, &adapter);
        if (next == DXGI_ERROR_NOT_FOUND) break;
        check(next, "EnumAdapters1");
        for (UINT j = 0; ; ++j) {
            ComPtr<IDXGIOutput> output;
            const HRESULT result = adapter->EnumOutputs(j, &output);
            if (result == DXGI_ERROR_NOT_FOUND) break;
            check(result, "EnumOutputs");
            DXGI_OUTPUT_DESC desc{};
            check(output->GetDesc(&desc), "Get output");
            if (desc.Monitor != monitor) continue;

            ComPtr<IDXGIOutput6> output6;
            check(output.As(&output6), "Query IDXGIOutput6");
            DXGI_OUTPUT_DESC1 details{};
            check(output6->GetDesc1(&details), "Get display color space");
            return details.ColorSpace == hdrSpace;
        }
    }
    std::cerr << "No DXGI output matched the window; using SDR.\n";
    return false;
}

struct Options {
    bool smokeTest = false;
    bool benchmark = false;
    bool warp = false;
    bool headless = false;
    bool oneSyncMode = false;
    lab::SyncMode sync = lab::SyncMode::waitEachFrame;
    unsigned frames = 600;
    unsigned repeats = 3;
    std::filesystem::path csv = "sync-benchmark.csv";
};

int run(const Options& options) {
    Controls controls;
    WNDCLASS wc{};
    wc.lpfnWndProc = windowProc;
    wc.hInstance = GetModuleHandle(nullptr);
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = L"LuminanceLab";
    checkWin32(RegisterClass(&wc) != 0, "RegisterClass");
    const HWND window = CreateWindow(wc.lpszClassName, L"D3D12 Luminance Lab", WS_OVERLAPPEDWINDOW,
                                     CW_USEDEFAULT, CW_USEDEFAULT, 1120, 700, nullptr, nullptr,
                                     wc.hInstance, &controls);
    checkWin32(window != nullptr, "CreateWindow");

    ComPtr<IDXGIFactory4> factory;
    check(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)), "CreateDXGIFactory2");
    ComPtr<IDXGIAdapter1> selectedAdapter;
    if (options.warp) {
        check(factory->EnumWarpAdapter(IID_PPV_ARGS(&selectedAdapter)), "EnumWarpAdapter");
    }
    lab::Renderer renderer(selectedAdapter.Get(), options.benchmark);
    const auto pipeline = renderer.createPipeline("DisplayScene");
    ComPtr<IDXGIAdapter1> adapter;
    check(factory->EnumAdapterByLuid(renderer.device()->GetAdapterLuid(), IID_PPV_ARGS(&adapter)),
          "Find rendering adapter");
    DXGI_ADAPTER_DESC1 gpu{};
    check(adapter->GetDesc1(&gpu), "Get adapter description");
    std::wcout << L"Adapter: " << gpu.Description << L'\n';

    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Format = lab::format;
    desc.SampleDesc = {1, 0};
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    ComPtr<IDXGISwapChain1> swap1;
    check(factory->CreateSwapChainForHwnd(renderer.queue(), window, &desc, nullptr, nullptr, &swap1),
          "CreateSwapChainForHwnd");
    check(factory->MakeWindowAssociation(window, DXGI_MWA_NO_ALT_ENTER), "MakeWindowAssociation");
    ComPtr<IDXGISwapChain3> swap;
    check(swap1.As(&swap), "Query IDXGISwapChain3");
    check(swap->GetDesc1(&desc), "Get swap chain size");
    if (options.benchmark) {
        RECT client{};
        checkWin32(GetClientRect(window, &client) != 0, "GetClientRect");
        if (!client.right || !client.bottom) throw std::runtime_error("Benchmark window has no drawable area.");
        const auto width = static_cast<UINT>(client.right);
        const auto height = static_cast<UINT>(client.bottom);
        if (width != desc.Width || height != desc.Height) {
            check(swap->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, 0), "ResizeBuffers");
        }
        UINT support = 0;
        check(swap->CheckColorSpaceSupport(hdrSpace, &support), "CheckColorSpaceSupport");
        const bool hdr = hdrActive(factory.Get(), window) &&
                         (support & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT);
        check(swap->SetColorSpace1(hdr ? hdrSpace : sdrSpace), "SetColorSpace1");

        struct CpuSample {
            unsigned trial;
            lab::SyncMode mode;
            std::uint64_t frame;
            double frameMs;
            double presentMs;
        };
        std::vector<CpuSample> cpu;
        std::vector<lab::SyncMode> modes;
        if (options.oneSyncMode) {
            modes.push_back(options.sync);
        } else {
            modes = {lab::SyncMode::waitEachFrame, lab::SyncMode::fencedRing};
        }
        std::uint64_t frame = 0;
        constexpr unsigned warmupFrames = 120;
        if (!options.headless) ShowWindow(window, SW_SHOW);
        for (unsigned trial = 0; trial < options.repeats; ++trial) {
            for (std::size_t orderIndex = 0; orderIndex < modes.size(); ++orderIndex) {
                const auto modeIndex = modes.size() == 2 && trial % 2 != 0
                    ? modes.size() - orderIndex - 1 : orderIndex;
                const auto mode = modes[modeIndex];
                renderer.waitIdle();
                std::wstring benchmarkTitle = L"Luminance Lab benchmark | ";
                benchmarkTitle += lab::syncModeName(mode);
                checkWin32(SetWindowText(window, benchmarkTitle.c_str()) != 0, "SetWindowText benchmark");
                for (unsigned i = 0; i < warmupFrames + options.frames; ++i, ++frame) {
                    ComPtr<ID3D12Resource> buffer;
                    check(swap->GetBuffer(swap->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&buffer)), "GetBuffer");
                    const auto begin = std::chrono::steady_clock::now();
                    renderer.draw(buffer.Get(), pipeline.Get(), {hdr, true, 0, static_cast<std::uint32_t>(frame % 4 + 1)},
                                  mode);
                    const auto beforePresent = std::chrono::steady_clock::now();
                    check(swap->Present(0, 0), "Benchmark Present");
                    const auto end = std::chrono::steady_clock::now();
                    if (i >= warmupFrames) {
                        const auto milliseconds = [](auto duration) {
                            return std::chrono::duration<double, std::milli>(duration).count();
                        };
                        cpu.push_back({trial + 1, mode, frame, milliseconds(end - begin),
                                       milliseconds(end - beforePresent)});
                    }
                }
                renderer.waitIdle();
            }
        }
        const auto gpu = renderer.takeGpuSamples();
        std::map<std::uint64_t, double> gpuByFrame;
        for (const auto& sample : gpu) gpuByFrame.emplace(sample.frame, sample.milliseconds);
        if (cpu.size() != static_cast<std::size_t>(options.frames) * options.repeats * modes.size()) {
            throw std::runtime_error("Benchmark did not collect every requested CPU frame.");
        }
        for (const auto& sample : cpu) {
            if (gpuByFrame.find(sample.frame) == gpuByFrame.end()) {
                throw std::runtime_error("GPU timestamp missing for frame " + std::to_string(sample.frame));
            }
        }
        std::ofstream output(options.csv, std::ios::trunc);
        output.exceptions(std::ios::badbit | std::ios::failbit);
        output << "trial,mode,frame,width,height,cpu_frame_ms,present_call_ms,gpu_ms\n" << std::setprecision(12);
        for (const auto& sample : cpu) {
            const char* mode = sample.mode == lab::SyncMode::waitEachFrame ? "wait" : "ring";
            output << sample.trial << ',' << mode << ',' << sample.frame << ',' << width << ',' << height << ','
                   << sample.frameMs << ',' << sample.presentMs << ',' << gpuByFrame.at(sample.frame) << '\n';
        }
        output.close();
        std::cout << "Adapter: " << (options.warp ? "WARP" : "default D3D12 adapter")
                  << "; display: " << (hdr ? "HDR10" : "SDR") << "; resolution: " << width << 'x' << height
                  << "; warmup: " << warmupFrames
                  << "; measured frames per mode and trial: " << options.frames << "; trials: "
                  << options.repeats << "\nCSV: " << std::filesystem::absolute(options.csv).string() << '\n';
        return 0;
    }
    auto present = [&] {
        RECT client{};
        checkWin32(GetClientRect(window, &client) != 0, "GetClientRect");
        if (!client.right || !client.bottom) {
            if (options.smokeTest) throw std::runtime_error("Test window has no drawable area");
            return;
        }
        const auto width = static_cast<UINT>(client.right);
        const auto height = static_cast<UINT>(client.bottom);
        if (width != desc.Width || height != desc.Height) {
            check(swap->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, 0), "ResizeBuffers");
            desc.Width = width;
            desc.Height = height;
        }
        if (!factory->IsCurrent()) {
            check(CreateDXGIFactory2(0, IID_PPV_ARGS(factory.ReleaseAndGetAddressOf())), "Refresh DXGI factory");
        }
        UINT support = 0;
        check(swap->CheckColorSpaceSupport(hdrSpace, &support), "CheckColorSpaceSupport");
        const bool hdr = hdrActive(factory.Get(), window) && (support & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT);
        check(swap->SetColorSpace1(hdr ? hdrSpace : sdrSpace), "SetColorSpace1");
        const float black = controls.blackSteps / 100.0f;
        std::wostringstream title;
        title << L"D3D12 Luminance Lab | " << (hdr ? L"HDR10 (PQ / BT.2020)" : L"SDR (gamma 2.2 / Rec.709)")
              << L" | T: " << (controls.toneMap ? L"tone mapped" : L"bypass")
              << L" | " << lab::syncModeName(controls.sync)
              << L" | " << (controls.animate ? L"F: animation on" : L"F: animation off")
              << L" | Up/Down: black " << std::fixed << std::setprecision(2) << black << L" nits";
        checkWin32(SetWindowText(window, title.str().c_str()) != 0, "SetWindowText");

        ComPtr<ID3D12Resource> buffer;
        check(swap->GetBuffer(swap->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&buffer)), "GetBuffer");
        const auto marker = controls.animate || controls.sync == lab::SyncMode::unsafeSharedBuffer
            ? ++controls.frame % 4 + 1 : 0;
        renderer.draw(buffer.Get(), pipeline.Get(), {hdr, controls.toneMap, black, marker}, controls.sync);
        const HRESULT result = swap->Present(1, 0);
        check(result, "Present");
        if (options.smokeTest) {
            std::wcout << title.str() << L" | " << width << L'x' << height
                       << L" | Present: 0x" << std::hex << result << std::dec << L'\n';
            if (result != S_OK) throw std::runtime_error("Test window did not present normally");
        }
    };

    if (options.smokeTest) {
        present();
        const auto originalWidth = desc.Width;
        checkWin32(SetWindowPos(window, nullptr, 0, 0, 800, 540, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE) != 0,
                   "Resize test window");
        controls.toneMap = false;
        present();
        if (desc.Width == originalWidth) throw std::runtime_error("Test window did not resize");
        DestroyWindow(window);
        return 0;
    }

    checkWin32(SetTimer(window, 1, 16, nullptr) != 0, "SetTimer");
    ShowWindow(window, SW_SHOW);
    MSG message{};
    for (;;) {
        const BOOL result = GetMessage(&message, nullptr, 0, 0);
        checkWin32(result != -1, "GetMessage");
        if (!result) {
            KillTimer(window, 1);
            renderer.waitIdle();
            return 0;
        }
        TranslateMessage(&message);
        DispatchMessage(&message);
        if (controls.redraw && IsWindow(window) && !IsIconic(window)) {
            controls.redraw = false;
            present();
        }
    }
}
} // namespace

int main(int argc, char** argv) {
    try {
        Options options;
        bool seenSmoke = false;
        bool seenBenchmark = false;
        for (int i = 1; i < argc; ++i) {
            const std::string_view arg(argv[i]);
            if (arg == "--smoke-test" && !seenSmoke && !seenBenchmark) {
                options.smokeTest = seenSmoke = true;
            } else if (arg == "--benchmark" && !seenBenchmark && !seenSmoke) {
                options.benchmark = seenBenchmark = true;
                if (i + 1 < argc && argv[i + 1][0] >= '0' && argv[i + 1][0] <= '9') {
                    options.frames = static_cast<unsigned>(std::stoul(argv[++i]));
                }
            } else if (arg == "--adapter" && i + 1 < argc && options.benchmark) {
                const std::string_view adapter(argv[++i]);
                if (adapter == "warp") options.warp = true;
                else if (adapter == "hardware") options.warp = false;
                else throw std::invalid_argument("--adapter must be 'hardware' or 'warp'");
            } else if (arg == "--repeats" && i + 1 < argc && options.benchmark) {
                options.repeats = static_cast<unsigned>(std::stoul(argv[++i]));
            } else if (arg == "--sync" && i + 1 < argc && options.benchmark) {
                const std::string_view sync(argv[++i]);
                if (sync == "wait") options.sync = lab::SyncMode::waitEachFrame;
                else if (sync == "ring") options.sync = lab::SyncMode::fencedRing;
                else throw std::invalid_argument("--sync must be 'wait' or 'ring'; the unsafe mode is interactive only");
                options.oneSyncMode = true;
            } else if (arg == "--headless" && options.benchmark) {
                options.headless = true;
            } else if (arg == "--output" && i + 1 < argc && options.benchmark) {
                options.csv = argv[++i];
            } else {
                throw std::invalid_argument("Unknown or incomplete option: " + std::string(arg));
            }
        }
        if (options.frames == 0 || options.frames > 10000) {
            throw std::invalid_argument("Benchmark frame count must be between 1 and 10000.");
        }
        if (options.repeats == 0 || options.repeats > 10) {
            throw std::invalid_argument("Benchmark trial count must be between 1 and 10.");
        }
        return run(options);
    } catch (const std::exception& error) {
        std::cerr << "Luminance Lab: " << error.what() << '\n';
        return 1;
    }
}
