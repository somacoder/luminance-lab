#pragma once

#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <cstdint>
#include <vector>

namespace lab {
using Microsoft::WRL::ComPtr;

constexpr DXGI_FORMAT format = DXGI_FORMAT_R10G10B10A2_UNORM;
constexpr std::uint32_t framesInFlight = 3;

void check(HRESULT result, const char* operation);

enum class SyncMode {
    waitEachFrame,
    fencedRing,
    unsafeSharedBuffer
};

const wchar_t* syncModeName(SyncMode mode);

struct Settings {
    bool hdr;
    bool toneMap;
    float blackNits;
    std::uint32_t frameTag = 0;
};

struct GpuSample {
    std::uint64_t frame;
    double milliseconds;
};

class Renderer {
public:
    explicit Renderer(IDXGIAdapter* adapter, bool enableTimestamps = false);
    ~Renderer();
    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    ID3D12Device* device() const { return device_.Get(); }
    ID3D12CommandQueue* queue() const { return queue_.Get(); }
    ComPtr<ID3D12PipelineState> createPipeline(const char* pixelEntry) const;
    std::uint64_t timestampFrequency() const { return timestampFrequency_; }
    void waitIdle();
    std::vector<GpuSample> takeGpuSamples();

    // Targets enter and leave in COMMON (also PRESENT). Select unsafeSharedBuffer only to
    // deliberately overwrite upload memory while earlier GPU submissions may still read it.
    void draw(ID3D12Resource* target, ID3D12PipelineState* pipeline, Settings settings,
              SyncMode mode = SyncMode::waitEachFrame,
              const D3D12_TEXTURE_COPY_LOCATION* readback = nullptr);

private:
    struct FrameContext {
        ComPtr<ID3D12CommandAllocator> allocator;
        ComPtr<ID3D12Resource> constants;
        std::uint8_t* mappedConstants = nullptr;
        ComPtr<ID3D12Resource> timestampReadback;
        std::uint64_t fenceValue = 0;
        std::uint64_t frame = 0;
        bool hasTimestamp = false;
    };

    void waitForFence(std::uint64_t value);
    void waitForContext(std::uint32_t index);
    void collectTimestamp(FrameContext& context);

    ComPtr<ID3D12Device> device_;
    ComPtr<ID3D12CommandQueue> queue_;
    FrameContext contexts_[framesInFlight];
    ComPtr<ID3D12GraphicsCommandList> list_;
    ComPtr<ID3D12RootSignature> root_;
    ComPtr<ID3D12DescriptorHeap> rtvHeap_;
    ComPtr<ID3D12QueryHeap> timestampHeap_;
    ComPtr<ID3D12Fence> fence_;
    HANDLE fenceEvent_ = nullptr;
    bool timestampsEnabled_ = false;
    std::uint64_t timestampFrequency_ = 0;
    std::uint64_t nextFenceValue_ = 0;
    std::uint64_t nextFrame_ = 0;
    std::vector<GpuSample> gpuSamples_;
};
} // namespace lab
