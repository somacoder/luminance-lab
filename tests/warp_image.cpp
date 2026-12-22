#include "renderer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <system_error>
#include <vector>

namespace {
using lab::check;
using lab::ComPtr;
using Image = std::vector<std::uint32_t>;

// This size catches a PQ rounding regression and exercises row-pitch padding.
constexpr UINT width = 1120;
constexpr UINT height = 630;

Image capture(lab::Renderer& renderer, ID3D12PipelineState* pipeline, lab::Settings settings,
              lab::SyncMode mode = lab::SyncMode::waitEachFrame) {
    auto* device = renderer.device();
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = width;
    desc.Height = height;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.Format = lab::format;
    desc.SampleDesc = {1, 0};
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    ComPtr<ID3D12Resource> texture;
    check(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COMMON,
                                          nullptr, IID_PPV_ARGS(&texture)), "Create test target");

    D3D12_TEXTURE_COPY_LOCATION copy{};
    copy.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    UINT64 bytes = 0;
    device->GetCopyableFootprints(&desc, 0, 1, 0, &copy.PlacedFootprint, nullptr, nullptr, &bytes);
    heap.Type = D3D12_HEAP_TYPE_READBACK;
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = bytes;
    desc.Height = 1;
    desc.Format = DXGI_FORMAT_UNKNOWN;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    desc.Flags = D3D12_RESOURCE_FLAG_NONE;
    ComPtr<ID3D12Resource> readback;
    check(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST,
                                          nullptr, IID_PPV_ARGS(&readback)), "Create readback buffer");
    copy.pResource = readback.Get();
    renderer.draw(texture.Get(), pipeline, settings, mode, &copy);
    renderer.waitIdle();

    Image pixels(width * height);
    void* data = nullptr;
    check(readback->Map(0, nullptr, &data), "Map readback");
    const auto* row = static_cast<const std::uint8_t*>(data) + copy.PlacedFootprint.Offset;
    for (UINT y = 0; y < height; ++y) {
        std::memcpy(pixels.data() + y * width, row + y * copy.PlacedFootprint.Footprint.RowPitch,
                    width * sizeof(pixels[0]));
    }
    const D3D12_RANGE noWrites{0, 0};
    readback->Unmap(0, &noWrites);
    return pixels;
}

void probe(const Image& image, UINT x, UINT y, std::array<int, 3> expected) {
    const auto pixel = image[y * width + x];
    for (unsigned channel = 0; channel < 3; ++channel) {
        const int value = (pixel >> (10 * channel)) & 1023;
        if (std::abs(value - expected[channel]) > 1 || (pixel >> 30) != 3) {
            std::ostringstream error;
            error << "At (" << x << ", " << y << ") expected RGB (" << expected[0] << ", "
                  << expected[1] << ", " << expected[2] << ") +/- 1 and opaque alpha, got packed 0x"
                  << std::hex << pixel;
            throw std::runtime_error(error.str());
        }
    }
}

void testOutput(lab::Renderer& renderer, ID3D12PipelineState* display, ID3D12PipelineState* reference,
                bool hdr) {
    std::cout << (hdr ? "HDR10" : "SDR") << ": fenced upload ring: " << std::flush;
    const auto control = capture(renderer, reference, {hdr, false, 0.0f});
    const auto bypass = capture(renderer, display, {hdr, false, 0.25f}, lab::SyncMode::fencedRing);
    const auto mismatch = std::mismatch(bypass.begin(), bypass.end(), control.begin());
    if (mismatch.first != bypass.end()) {
        const auto index = mismatch.first - bypass.begin();
        std::ostringstream message;
        message << "Bypass mismatch at (" << index % width << ", " << index / width
                << "): expected 0x" << std::hex << *mismatch.second << ", got 0x" << *mismatch.first;
        throw std::runtime_error(message.str());
    }
    std::cout << bypass.size() << " bit-exact bypass pixels; " << std::flush;

    // Independent 10-bit codes for 0, 0.1, 1, 10, 100, 203, 400, 1000 nits.
    // The mapped vectors use a 0.25-nit black floor and a 1000/100-nit peak.
    constexpr int pq[] = {0, 64, 153, 307, 520, 594, 668, 769};
    constexpr int gamma[] = {0, 44, 126, 359, 1023, 1023, 1023, 1023};
    constexpr int mappedPq[] = {93, 105, 165, 308, 510, 575, 631, 692};
    constexpr int mappedGamma[] = {67, 78, 139, 348, 747, 853, 925, 980};
    const auto mapped = capture(renderer, display, {hdr, true, 0.25f}, lab::SyncMode::fencedRing);
    for (UINT i = 0; i < 8; ++i) {
        const UINT x = (2 * i + 1) * width / 16;
        const int original = hdr ? pq[i] : gamma[i];
        const int adjusted = hdr ? mappedPq[i] : mappedGamma[i];
        probe(bypass, x, height - 1, {original, original, original});
        probe(mapped, x, height - 1, {adjusted, adjusted, adjusted});
    }
    constexpr std::array<int, 3> pqPrimaries[] = {{473, 278, 181}, {411, 511, 296}, {243, 160, 508}};
    constexpr std::array<int, 3> sdrPrimaries[] = {{1023, 0, 0}, {0, 1023, 0}, {0, 0, 1023}};
    for (UINT i = 0; i < 3; ++i) {
        probe(bypass, (2 * i + 1) * width / 6, height * 27 / 32, hdr ? pqPrimaries[i] : sdrPrimaries[i]);
    }
    std::cout << "gray steps, black floor and RGB primaries passed\n";
}
} // namespace

int main(int argc, char** argv) {
    try {
        if (argc > 2) throw std::runtime_error("Usage: warp_image_test [path to d3d10warp.dll]");
        if (argc == 2) {
            const auto path = std::filesystem::absolute(argv[1]);
            if (!LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32)) {
                throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), "Load WARP");
            }
            std::cout << "Loaded WARP: " << path << '\n';
        }
        ComPtr<IDXGIFactory4> factory;
        check(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)), "CreateDXGIFactory2");
        ComPtr<IDXGIAdapter1> warp;
        check(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp)), "EnumWarpAdapter");
        DXGI_ADAPTER_DESC1 desc{};
        check(warp->GetDesc1(&desc), "Get WARP adapter");
        if (!(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) {
            throw std::runtime_error("Expected a software adapter");
        }
        lab::Renderer renderer(warp.Get());
        const auto display = renderer.createPipeline("DisplayScene");
        const auto reference = renderer.createPipeline("ReferenceScene");
        testOutput(renderer, display.Get(), reference.Get(), true);
        testOutput(renderer, display.Get(), reference.Get(), false);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "WARP test failed: " << error.what() << '\n';
        return 1;
    }
}
