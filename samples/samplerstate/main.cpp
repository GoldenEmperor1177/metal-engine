// Sampler settings that change what a shader reads and are easy to drop without anyone noticing.
// One small draw each; the pixels are read back and compared with what Direct3D 12 defines.
#include <d3d12.h>
#include <dxgi1_4.h>
#include <metal_engine.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#ifdef __APPLE__
#include <Availability.h>
#endif

#ifdef ME_DXBC
#include "samplerstate_dxbc_shaders.h"
#else
#include "samplerstate_shaders.h"
#endif

#define CHECK(expr)                                                                                \
    do {                                                                                           \
        const HRESULT hr_ = (expr);                                                                \
        if (FAILED(hr_)) {                                                                         \
            std::fprintf(stderr, "%s failed: 0x%08x\n", #expr, (unsigned)hr_);                     \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)

namespace {

constexpr UINT kWidth = 128;
constexpr UINT kHeight = 8;
constexpr UINT kRow = kWidth * 4;

void print_diagnostic(const char* message) {
    std::fprintf(stderr, "metal-engine: %s\n", message);
}

// A LOD bias needs macOS 26 under Metal.
bool newer_samplers() {
#ifndef __APPLE__
    return true;
#elif __MAC_OS_X_VERSION_MAX_ALLOWED >= 260000
    if (__builtin_available(macOS 26.0, *)) {
        return true;
    }
    return false;
#else
    return false;
#endif
}

// One draw: which branch of the shader, which sampler of the heap, and the color it must give.
struct Case {
    const char* name;
    UINT which;
    UINT heap_slot;
    uint32_t color; // red in the low byte
    bool newer;
};

const Case kCases[] = {
    {"static LOD bias", 0, 0, 0xff00ff00, true},
    {"heap LOD bias", 1, 0, 0xff00ff00, true},
    {"heap without one", 4, 1, 0xff00004b, false},
    {"static mirror once", 2, 0, 0xff000064, false},
    {"the pixel stage's own sampler", 3, 0, 0xff000064, false},
};
constexpr UINT kCount = sizeof(kCases) / sizeof(kCases[0]);

D3D12_STATIC_SAMPLER_DESC static_sampler(UINT reg, D3D12_FILTER filter,
                                         D3D12_TEXTURE_ADDRESS_MODE address) {
    D3D12_STATIC_SAMPLER_DESC d = {};
    d.Filter = filter;
    d.AddressU = address;
    d.AddressV = address;
    d.AddressW = address;
    d.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
    d.MaxLOD = D3D12_FLOAT32_MAX;
    d.ShaderRegister = reg;
    d.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    return d;
}

} // namespace

int main() {
    ME_SetLogCallback(print_diagnostic);
    if (!ME_GpuIsAppleSilicon()) {
        std::printf(
            "samplerstate: this GPU has no a mirrored clamp to the edge, nothing to check\n");
        return 0;
    }
    ID3D12Device* device = nullptr;
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)));
    D3D12_COMMAND_QUEUE_DESC queue_desc = {};
    ID3D12CommandQueue* queue = nullptr;
    CHECK(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)));
    ID3D12CommandAllocator* allocator = nullptr;
    CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)));

    D3D12_DESCRIPTOR_RANGE ranges[2] = {};
    ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    ranges[0].NumDescriptors = 1;
    ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER;
    ranges[1].NumDescriptors = 1;
    ranges[1].BaseShaderRegister = 4;
    D3D12_ROOT_PARAMETER parameters[3] = {};
    parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameters[0].Constants = {0, 0, 1};
    parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameters[1].DescriptorTable = {1, &ranges[0]};
    parameters[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameters[2].DescriptorTable = {1, &ranges[1]};
    const D3D12_TEXTURE_ADDRESS_MODE clamp = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    D3D12_STATIC_SAMPLER_DESC samplers[4] = {
        static_sampler(0, D3D12_FILTER_MIN_MAG_MIP_POINT, clamp),
        static_sampler(3, D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT,
                       D3D12_TEXTURE_ADDRESS_MODE_MIRROR_ONCE),
        static_sampler(5, D3D12_FILTER_MIN_MAG_MIP_POINT, clamp),
        static_sampler(5, D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT, clamp),
    };
    samplers[0].MipLODBias = 1.0f;
    samplers[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
    D3D12_ROOT_SIGNATURE_DESC root_desc = {};
    root_desc.NumParameters = 3;
    root_desc.pParameters = parameters;
    root_desc.NumStaticSamplers = 4;
    root_desc.pStaticSamplers = samplers;
    ID3DBlob* blob = nullptr;
    CHECK(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, nullptr));
    ID3D12RootSignature* root = nullptr;
    CHECK(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                      IID_PPV_ARGS(&root)));
    blob->Release();

    D3D12_GRAPHICS_PIPELINE_STATE_DESC pso = {};
    pso.pRootSignature = root;
    pso.VS = {kSamplerStateVS, kSamplerStateVSSize};
    pso.PS = {kSamplerStatePS, kSamplerStatePSSize};
    pso.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    pso.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    pso.RasterizerState.DepthClipEnable = TRUE;
    pso.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    pso.SampleMask = 0xFFFFFFFF;
    pso.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pso.NumRenderTargets = 1;
    pso.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
    pso.SampleDesc.Count = 1;
    ID3D12PipelineState* pipeline = nullptr;
    CHECK(device->CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&pipeline)));

    // Four columns of red at the top level, green at the next and blue at the last.
    D3D12_HEAP_PROPERTIES default_heap = {};
    default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_HEAP_PROPERTIES upload_heap = {};
    upload_heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_HEAP_PROPERTIES readback_heap = {};
    readback_heap.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC source_desc = {};
    source_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    source_desc.Width = 4;
    source_desc.Height = 4;
    source_desc.DepthOrArraySize = 1;
    source_desc.MipLevels = 3;
    source_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    source_desc.SampleDesc.Count = 1;
    ID3D12Resource* source = nullptr;
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &source_desc,
                                          D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                          IID_PPV_ARGS(&source)));
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout[3] = {};
    UINT64 upload_size = 0;
    device->GetCopyableFootprints(&source_desc, 0, 3, 0, layout, nullptr, nullptr, &upload_size);
    D3D12_RESOURCE_DESC buffer = {};
    buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer.Width = upload_size;
    buffer.Height = 1;
    buffer.DepthOrArraySize = 1;
    buffer.MipLevels = 1;
    buffer.SampleDesc.Count = 1;
    buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ID3D12Resource* upload = nullptr;
    CHECK(device->CreateCommittedResource(&upload_heap, D3D12_HEAP_FLAG_NONE, &buffer,
                                          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                          IID_PPV_ARGS(&upload)));
    void* mapped = nullptr;
    CHECK(upload->Map(0, nullptr, &mapped));
    for (UINT mip = 0; mip < 3; ++mip) {
        const UINT side = 4U >> mip;
        for (UINT y = 0; y < side; ++y) {
            for (UINT x = 0; x < side; ++x) {
                const uint32_t texel = mip == 0   ? 0xff000000 | (50 * (x + 1))
                                       : mip == 1 ? 0xff00ff00
                                                  : 0xffff0000;
                std::memcpy(static_cast<unsigned char*>(mapped) + layout[mip].Offset +
                                size_t{y} * layout[mip].Footprint.RowPitch + size_t{x} * 4,
                            &texel, 4);
            }
        }
    }
    upload->Unmap(0, nullptr);

    D3D12_RESOURCE_DESC target_desc = source_desc;
    target_desc.Width = kWidth;
    target_desc.Height = kHeight;
    target_desc.MipLevels = 1;
    target_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    ID3D12Resource* target = nullptr;
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &target_desc,
                                          D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr,
                                          IID_PPV_ARGS(&target)));
    buffer.Width = UINT64{kRow} * kHeight;
    ID3D12Resource* readback = nullptr;
    CHECK(device->CreateCommittedResource(&readback_heap, D3D12_HEAP_FLAG_NONE, &buffer,
                                          D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                          IID_PPV_ARGS(&readback)));

    D3D12_DESCRIPTOR_HEAP_DESC heap_desc = {};
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    heap_desc.NumDescriptors = 1;
    ID3D12DescriptorHeap* rtv_heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&rtv_heap)));
    heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    ID3D12DescriptorHeap* views = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&views)));
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER;
    heap_desc.NumDescriptors = 2;
    ID3D12DescriptorHeap* sampler_heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&sampler_heap)));
    const D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtv_heap->GetCPUDescriptorHandleForHeapStart();
    device->CreateRenderTargetView(target, nullptr, rtv);
    device->CreateShaderResourceView(source, nullptr, views->GetCPUDescriptorHandleForHeapStart());
    const UINT step = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
    const D3D12_FILTER filters[2] = {D3D12_FILTER_MIN_MAG_MIP_POINT,
                                     D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT};
    D3D12_CPU_DESCRIPTOR_HANDLE slot = sampler_heap->GetCPUDescriptorHandleForHeapStart();
    for (UINT i = 0; i < 2; ++i) {
        D3D12_SAMPLER_DESC d = {};
        d.Filter = filters[i];
        d.AddressU = clamp;
        d.AddressV = clamp;
        d.AddressW = clamp;
        d.MipLODBias = i == 0 ? 1.0f : 0.0f;
        d.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
        d.MaxLOD = D3D12_FLOAT32_MAX;
        device->CreateSampler(&d, slot);
        slot.ptr += step;
    }

    ID3D12GraphicsCommandList* list = nullptr;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, pipeline,
                                    IID_PPV_ARGS(&list)));
    auto transition = [&](ID3D12Resource* resource, D3D12_RESOURCE_STATES before,
                          D3D12_RESOURCE_STATES after) {
        D3D12_RESOURCE_BARRIER barrier = {};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition.pResource = resource;
        barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        barrier.Transition.StateBefore = before;
        barrier.Transition.StateAfter = after;
        list->ResourceBarrier(1, &barrier);
    };
    for (UINT mip = 0; mip < 3; ++mip) {
        D3D12_TEXTURE_COPY_LOCATION to = {};
        to.pResource = source;
        to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        to.SubresourceIndex = mip;
        D3D12_TEXTURE_COPY_LOCATION from = {};
        from.pResource = upload;
        from.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        from.PlacedFootprint = layout[mip];
        list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
    }
    transition(source, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    list->SetGraphicsRootSignature(root);
    ID3D12DescriptorHeap* heaps[] = {views, sampler_heap};
    list->SetDescriptorHeaps(2, heaps);
    list->SetGraphicsRootDescriptorTable(1, views->GetGPUDescriptorHandleForHeapStart());
    list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    for (UINT i = 0; i < kCount; ++i) {
        const D3D12_VIEWPORT viewport = {
            8.0f * static_cast<float>(i), 0.0f, 4.0f, 4.0f, 0.0f, 1.0f};
        const D3D12_RECT scissor = {0, 0, kWidth, kHeight};
        list->RSSetViewports(1, &viewport);
        list->RSSetScissorRects(1, &scissor);
        list->SetGraphicsRoot32BitConstant(0, kCases[i].which, 0);
        D3D12_GPU_DESCRIPTOR_HANDLE handle = sampler_heap->GetGPUDescriptorHandleForHeapStart();
        handle.ptr += UINT64{kCases[i].heap_slot} * step;
        list->SetGraphicsRootDescriptorTable(2, handle);
        list->DrawInstanced(3, 1, 0, 0);
    }
    transition(target, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
    D3D12_TEXTURE_COPY_LOCATION from = {};
    from.pResource = target;
    from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    D3D12_TEXTURE_COPY_LOCATION to = {};
    to.pResource = readback;
    to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    to.PlacedFootprint.Footprint = {DXGI_FORMAT_R8G8B8A8_UNORM, kWidth, kHeight, 1, kRow};
    list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
    CHECK(list->Close());

    ID3D12CommandList* lists[] = {list};
    queue->ExecuteCommandLists(1, lists);
    ID3D12Fence* fence = nullptr;
    CHECK(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
    HANDLE fence_event = ME_CreateEvent(FALSE, FALSE);
    CHECK(queue->Signal(fence, 1));
    if (fence->GetCompletedValue() < 1) {
        CHECK(fence->SetEventOnCompletion(1, fence_event));
        ME_WaitForSingleObject(fence_event, ME_INFINITE);
    }

    CHECK(readback->Map(0, nullptr, &mapped));
    const bool newer = newer_samplers();
    if (!newer) {
        std::printf("samplerstate: this system has no LOD bias\n");
    }
    UINT wrong = 0;
    UINT total = 0;
    for (UINT i = 0; i < kCount; ++i) {
        const Case& c = kCases[i];
        if (c.newer && !newer) {
            continue;
        }
        uint32_t pixel;
        std::memcpy(
            &pixel,
            static_cast<const unsigned char*>(mapped) + size_t{kRow} + (8 * size_t{i} + 1) * 4, 4);
        ++total;
        bool same = true;
        for (int shift = 0; shift < 32; shift += 8) {
            const int off = static_cast<int>((pixel >> shift) & 0xff) -
                            static_cast<int>((c.color >> shift) & 0xff);
            same = same && std::abs(off) <= 1;
        }
        if (!same) {
            std::printf("samplerstate: %s: %08x, expected %08x\n", c.name, pixel, c.color);
            ++wrong;
        }
    }
    std::printf("samplerstate: %u of %u values wrong\n", wrong, total);
    readback->Unmap(0, nullptr);

    ME_CloseHandle(fence_event);
    fence->Release();
    list->Release();
    sampler_heap->Release();
    views->Release();
    rtv_heap->Release();
    readback->Release();
    target->Release();
    upload->Release();
    source->Release();
    pipeline->Release();
    root->Release();
    allocator->Release();
    queue->Release();
    device->Release();
    return wrong == 0 ? 0 : 1;
}
