#include "renderer.h"
#include "luminance_shader.h"

#include <d3dcompiler.h>
#include <array>
#include <cstring>
#include <sstream>
#include <stdexcept>
#include <system_error>

namespace lab {
void check(HRESULT result, const char* operation) {
    if (FAILED(result)) {
        std::ostringstream error;
        error << operation << " failed (HRESULT 0x" << std::hex << static_cast<unsigned long>(result) << ')';
        throw std::runtime_error(error.str());
    }
}

const wchar_t* syncModeName(SyncMode mode) {
    switch (mode) {
    case SyncMode::waitEachFrame: return L"wait";
    case SyncMode::fencedRing: return L"ring";
    case SyncMode::unsafeSharedBuffer: return L"UNSAFE shared upload";
    }
    return L"unknown";
}

namespace {
struct Constants {
    UINT width, height, hdr, toneMap;
    float blackNits;
    UINT frameTag;
};
static_assert(sizeof(Constants) <= 256, "The root CBV must fit in one aligned upload slot.");
constexpr UINT timestampCount = framesInFlight * 2;

ComPtr<ID3DBlob> compile(const char* entry, const char* profile) {
    ComPtr<ID3DBlob> code, diagnostics;
    constexpr UINT flags = D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_IEEE_STRICTNESS |
                           D3DCOMPILE_WARNINGS_ARE_ERRORS;
    const HRESULT result = D3DCompile(shaderSource, sizeof(shaderSource) - 1, "luminance.hlsl",
                                      nullptr, nullptr, entry, profile, flags, 0, &code, &diagnostics);
    if (FAILED(result) && diagnostics) {
        throw std::runtime_error(static_cast<const char*>(diagnostics->GetBufferPointer()));
    }
    check(result, entry);
    return code;
}

ComPtr<ID3D12Resource> createBuffer(ID3D12Device* device, D3D12_HEAP_TYPE heapType, UINT64 size,
                                    D3D12_RESOURCE_STATES initialState) {
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = heapType;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = size;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc = {1, 0};
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ComPtr<ID3D12Resource> buffer;
    check(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, initialState, nullptr,
                                          IID_PPV_ARGS(&buffer)), "Create frame buffer");
    return buffer;
}
} // namespace

Renderer::Renderer(IDXGIAdapter* adapter, bool enableTimestamps) : timestampsEnabled_(enableTimestamps) {
    check(D3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device_)), "D3D12CreateDevice");
    D3D12_COMMAND_QUEUE_DESC queueDesc{};
    queueDesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    check(device_->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&queue_)), "CreateCommandQueue");
    for (auto& context : contexts_) {
        check(device_->CreateCommandAllocator(queueDesc.Type, IID_PPV_ARGS(&context.allocator)),
              "CreateCommandAllocator");
        context.constants = createBuffer(device_.Get(), D3D12_HEAP_TYPE_UPLOAD, 256,
                                         D3D12_RESOURCE_STATE_GENERIC_READ);
        D3D12_RANGE noReads{0, 0};
        void* mappedConstants = nullptr;
        check(context.constants->Map(0, &noReads, &mappedConstants), "Map constant buffer");
        context.mappedConstants = static_cast<std::uint8_t*>(mappedConstants);
        if (timestampsEnabled_) {
            context.timestampReadback = createBuffer(device_.Get(), D3D12_HEAP_TYPE_READBACK,
                                                     sizeof(std::uint64_t) * 2,
                                                     D3D12_RESOURCE_STATE_COPY_DEST);
        }
    }
    check(device_->CreateCommandList(0, queueDesc.Type, contexts_[0].allocator.Get(), nullptr,
                                     IID_PPV_ARGS(&list_)), "CreateCommandList");
    check(list_->Close(), "Close initial list");
    check(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_)), "CreateFence");
    fenceEvent_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!fenceEvent_) {
        throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), "CreateEventW fence");
    }

    D3D12_DESCRIPTOR_HEAP_DESC heap{};
    heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    heap.NumDescriptors = framesInFlight;
    check(device_->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&rtvHeap_)), "CreateDescriptorHeap");

    if (timestampsEnabled_) {
        D3D12_QUERY_HEAP_DESC queryHeap{};
        queryHeap.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
        queryHeap.Count = timestampCount;
        check(device_->CreateQueryHeap(&queryHeap, IID_PPV_ARGS(&timestampHeap_)), "CreateQueryHeap");
        check(queue_->GetTimestampFrequency(&timestampFrequency_), "GetTimestampFrequency");
        if (timestampFrequency_ == 0) throw std::runtime_error("D3D12 returned a zero timestamp frequency.");
    }

    D3D12_ROOT_PARAMETER parameter{};
    parameter.ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    parameter.Descriptor.ShaderRegister = 0;
    parameter.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_ROOT_SIGNATURE_DESC signature{};
    signature.NumParameters = 1;
    signature.pParameters = &parameter;
    ComPtr<ID3DBlob> serialized;
    check(D3D12SerializeRootSignature(&signature, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, nullptr),
          "D3D12SerializeRootSignature");
    check(device_->CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(),
                                       IID_PPV_ARGS(&root_)), "CreateRootSignature");
}

Renderer::~Renderer() {
    if (fenceEvent_) CloseHandle(fenceEvent_);
    for (auto& context : contexts_) {
        if (context.constants && context.mappedConstants) {
            const D3D12_RANGE noWrites{0, 0};
            context.constants->Unmap(0, &noWrites);
        }
    }
}

ComPtr<ID3D12PipelineState> Renderer::createPipeline(const char* pixelEntry) const {
    const auto vs = compile("FullScreen", "vs_5_0");
    const auto ps = compile(pixelEntry, "ps_5_0");
    D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
    desc.pRootSignature = root_.Get();
    desc.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
    desc.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
    desc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    desc.SampleMask = UINT_MAX;
    desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    desc.RasterizerState.DepthClipEnable = TRUE;
    desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    desc.NumRenderTargets = 1;
    desc.RTVFormats[0] = format;
    desc.SampleDesc = {1, 0};
    ComPtr<ID3D12PipelineState> pipeline;
    check(device_->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&pipeline)), "CreateGraphicsPipelineState");
    return pipeline;
}

void Renderer::waitForFence(std::uint64_t value) {
    const auto complete = fence_->GetCompletedValue();
    if (complete == UINT64_MAX) throw std::runtime_error("D3D12 fence reports device removal.");
    if (complete >= value) return;
    check(fence_->SetEventOnCompletion(value, fenceEvent_), "SetEventOnCompletion");
    const DWORD result = WaitForSingleObject(fenceEvent_, INFINITE);
    if (result != WAIT_OBJECT_0) {
        std::ostringstream error;
        error << "WaitForSingleObject failed (Win32 error " << GetLastError() << ')';
        throw std::runtime_error(error.str());
    }
    check(device_->GetDeviceRemovedReason(), "Device status after fence wait");
}

void Renderer::collectTimestamp(FrameContext& context) {
    if (!context.hasTimestamp) return;
    const D3D12_RANGE range{0, sizeof(std::uint64_t) * 2};
    void* data = nullptr;
    check(context.timestampReadback->Map(0, &range, &data), "Map timestamp readback");
    const auto* values = static_cast<const std::uint64_t*>(data);
    if (values[1] < values[0]) {
        const D3D12_RANGE noWrites{0, 0};
        context.timestampReadback->Unmap(0, &noWrites);
        throw std::runtime_error("D3D12 timestamp counter wrapped between frame queries.");
    }
    const auto elapsed = values[1] - values[0];
    const D3D12_RANGE noWrites{0, 0};
    context.timestampReadback->Unmap(0, &noWrites);
    gpuSamples_.push_back({context.frame,
                           static_cast<double>(elapsed) * 1000.0 / static_cast<double>(timestampFrequency_)});
    context.hasTimestamp = false;
}

void Renderer::waitForContext(std::uint32_t index) {
    auto& context = contexts_[index];
    if (context.fenceValue != 0) {
        waitForFence(context.fenceValue);
        collectTimestamp(context);
    }
}

void Renderer::waitIdle() {
    const std::uint64_t value = ++nextFenceValue_;
    check(queue_->Signal(fence_.Get(), value), "Signal idle fence");
    waitForFence(value);
    for (auto& context : contexts_) {
        collectTimestamp(context);
        context.fenceValue = 0;
    }
}

std::vector<GpuSample> Renderer::takeGpuSamples() {
    std::vector<GpuSample> result;
    result.swap(gpuSamples_);
    return result;
}

void Renderer::draw(ID3D12Resource* target, ID3D12PipelineState* pipeline, Settings settings,
                    SyncMode mode, const D3D12_TEXTURE_COPY_LOCATION* readback) {
    const auto desc = target->GetDesc();
    const std::uint32_t slot = mode == SyncMode::waitEachFrame ? 0u
        : static_cast<std::uint32_t>(nextFrame_ % framesInFlight);
    // The allocator, query range and RTV descriptor always use their own retired frame slot.
    // Unsafe mode deliberately chooses slot zero's upload memory for every outstanding draw.
    waitForContext(slot);
    const std::uint32_t uploadSlot = mode == SyncMode::unsafeSharedBuffer ? 0u : slot;
    auto& context = contexts_[slot];
    auto& upload = contexts_[uploadSlot];
    const Constants constants{static_cast<UINT>(desc.Width), desc.Height, settings.hdr,
                              settings.toneMap, settings.blackNits, settings.frameTag};
    std::memcpy(upload.mappedConstants, &constants, sizeof(constants));
    const D3D12_VIEWPORT viewport{0, 0, static_cast<float>(desc.Width), static_cast<float>(desc.Height), 0, 1};
    const D3D12_RECT scissor{0, 0, static_cast<LONG>(desc.Width), static_cast<LONG>(desc.Height)};
    auto rtv = rtvHeap_->GetCPUDescriptorHandleForHeapStart();
    rtv.ptr += static_cast<SIZE_T>(slot) * device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    device_->CreateRenderTargetView(target, nullptr, rtv);

    check(context.allocator->Reset(), "Reset frame allocator");
    check(list_->Reset(context.allocator.Get(), pipeline), "Reset list");
    auto transition = [&](D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition = {target, 0, before, after};
        list_->ResourceBarrier(1, &barrier);
    };
    transition(D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_RENDER_TARGET);
    if (timestampsEnabled_) {
        list_->EndQuery(timestampHeap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, slot * 2);
    }
    list_->SetGraphicsRootSignature(root_.Get());
    list_->SetGraphicsRootConstantBufferView(0, upload.constants->GetGPUVirtualAddress());
    list_->RSSetViewports(1, &viewport);
    list_->RSSetScissorRects(1, &scissor);
    list_->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    list_->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    list_->DrawInstanced(3, 1, 0, 0);
    if (timestampsEnabled_) {
        list_->EndQuery(timestampHeap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, slot * 2 + 1);
        list_->ResolveQueryData(timestampHeap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, slot * 2, 2,
                                context.timestampReadback.Get(), 0);
    }
    if (readback) {
        transition(D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
        D3D12_TEXTURE_COPY_LOCATION source{};
        source.pResource = target;
        source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        list_->CopyTextureRegion(readback, 0, 0, 0, &source, nullptr);
        transition(D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
    } else {
        transition(D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COMMON);
    }

    check(list_->Close(), "Close list");
    ID3D12CommandList* lists[]{list_.Get()};
    queue_->ExecuteCommandLists(1, lists);
    const std::uint64_t submitted = ++nextFenceValue_;
    check(queue_->Signal(fence_.Get(), submitted), "Signal frame fence");
    context.fenceValue = submitted;
    context.frame = nextFrame_;
    context.hasTimestamp = timestampsEnabled_;
    ++nextFrame_;

    if (mode == SyncMode::waitEachFrame) {
        waitForContext(slot);
    }
    check(device_->GetDeviceRemovedReason(), "Device status after submission");
}
} // namespace lab
