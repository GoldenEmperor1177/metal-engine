// Renders into single mip levels and layers of an array texture through render target views,
// writes one layer of a mip through an array unordered access view, reads every subresource back
// and checks the pixels.
#include <d3d12.h>
#include <dxgi1_4.h>
#include <metal_engine.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

#ifdef ME_DXBC
#include "arrayslices_dxbc_shaders.h"
#else
#include "arrayslices_shaders.h"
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

void print_diagnostic(const char* message) {
    std::fprintf(stderr, "metal-engine: %s\n", message);
}

constexpr UINT kSize = 8;
constexpr UINT kMips = 2;
constexpr UINT kLayers = 3;
constexpr UINT kPitch = 256;
constexpr UINT kSlot = 2048; // bytes reserved per readback subresource

D3D12_RESOURCE_FLAGS flags_of(uint32_t bits) {
    D3D12_RESOURCE_FLAGS flags;
    std::memcpy(&flags, &bits, sizeof flags);
    return flags;
}

} // namespace

int main() {
    ME_SetLogCallback(print_diagnostic);
    ID3D12Device* device = nullptr;
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)));
    D3D12_COMMAND_QUEUE_DESC queue_desc = {};
    queue_desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    ID3D12CommandQueue* queue = nullptr;
    CHECK(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)));
    ID3D12CommandAllocator* allocator = nullptr;
    CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)));

    D3D12_DESCRIPTOR_RANGE range = {};
    range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    range.NumDescriptors = 1;
    range.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;
    D3D12_ROOT_PARAMETER root_parameter = {};
    root_parameter.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    root_parameter.DescriptorTable = {1, &range};
    root_parameter.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    D3D12_ROOT_SIGNATURE_DESC root_desc = {};
    root_desc.NumParameters = 1;
    root_desc.pParameters = &root_parameter;
    ID3DBlob* signature = nullptr;
    ID3DBlob* errors = nullptr;
    CHECK(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &signature,
                                      &errors));
    ID3D12RootSignature* root_signature = nullptr;
    CHECK(device->CreateRootSignature(0, signature->GetBufferPointer(), signature->GetBufferSize(),
                                      IID_PPV_ARGS(&root_signature)));
    D3D12_COMPUTE_PIPELINE_STATE_DESC pso_desc = {};
    pso_desc.pRootSignature = root_signature;
    pso_desc.CS = {kArraySlicesCS, kArraySlicesCSSize};
    ID3D12PipelineState* pipeline = nullptr;
    CHECK(device->CreateComputePipelineState(&pso_desc, IID_PPV_ARGS(&pipeline)));

    D3D12_HEAP_PROPERTIES default_heap = {};
    default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_HEAP_PROPERTIES readback_heap = {};
    readback_heap.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC texture_desc = {};
    texture_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    texture_desc.Width = kSize;
    texture_desc.Height = kSize;
    texture_desc.DepthOrArraySize = kLayers;
    texture_desc.MipLevels = kMips;
    texture_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    texture_desc.SampleDesc.Count = 1;
    texture_desc.Flags = flags_of(uint32_t{D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET} |
                                  uint32_t{D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS});
    ID3D12Resource* texture = nullptr;
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &texture_desc,
                                          D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr,
                                          IID_PPV_ARGS(&texture)));
    D3D12_RESOURCE_DESC buffer_desc = {};
    buffer_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer_desc.Width = UINT64{kMips} * kLayers * kSlot;
    buffer_desc.Height = 1;
    buffer_desc.DepthOrArraySize = 1;
    buffer_desc.MipLevels = 1;
    buffer_desc.SampleDesc.Count = 1;
    buffer_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ID3D12Resource* readback = nullptr;
    CHECK(device->CreateCommittedResource(&readback_heap, D3D12_HEAP_FLAG_NONE, &buffer_desc,
                                          D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                          IID_PPV_ARGS(&readback)));

    // Four render target views: mip 0 of each layer, and mip 1 of layer 1.
    D3D12_DESCRIPTOR_HEAP_DESC rtv_heap_desc = {};
    rtv_heap_desc.NumDescriptors = 4;
    rtv_heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    ID3D12DescriptorHeap* rtv_heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&rtv_heap_desc, IID_PPV_ARGS(&rtv_heap)));
    const UINT rtv_step = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    const UINT rtv_mip[4] = {0, 0, 0, 1};
    const UINT rtv_layer[4] = {0, 1, 2, 1};
    D3D12_CPU_DESCRIPTOR_HANDLE rtv[4];
    for (UINT i = 0; i < 4; ++i) {
        rtv[i] = rtv_heap->GetCPUDescriptorHandleForHeapStart();
        rtv[i].ptr += size_t{i} * rtv_step;
        D3D12_RENDER_TARGET_VIEW_DESC view = {};
        view.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        view.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DARRAY;
        view.Texture2DArray.MipSlice = rtv_mip[i];
        view.Texture2DArray.FirstArraySlice = rtv_layer[i];
        view.Texture2DArray.ArraySize = 1;
        device->CreateRenderTargetView(texture, &view, rtv[i]);
    }

    // An unordered access view of layers 1 and 2 at mip 1.
    D3D12_DESCRIPTOR_HEAP_DESC heap_desc = {};
    heap_desc.NumDescriptors = 1;
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    ID3D12DescriptorHeap* heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&heap)));
    D3D12_UNORDERED_ACCESS_VIEW_DESC uav_desc = {};
    uav_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    uav_desc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2DARRAY;
    uav_desc.Texture2DArray.MipSlice = 1;
    uav_desc.Texture2DArray.FirstArraySlice = 1;
    uav_desc.Texture2DArray.ArraySize = 2;
    device->CreateUnorderedAccessView(texture, nullptr, &uav_desc,
                                      heap->GetCPUDescriptorHandleForHeapStart());

    const float colors[4][4] = {{1.0f, 0.2f, 0.4f, 1.0f},
                                {0.2f, 0.6f, 0.8f, 1.0f},
                                {0.4f, 1.0f, 0.2f, 1.0f},
                                {0.8f, 0.4f, 0.6f, 1.0f}};

    ID3D12GraphicsCommandList* list = nullptr;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, pipeline,
                                    IID_PPV_ARGS(&list)));
    for (UINT i = 0; i < 4; ++i) {
        list->ClearRenderTargetView(rtv[i], colors[i], 0, nullptr);
    }
    list->SetComputeRootSignature(root_signature);
    ID3D12DescriptorHeap* heaps[] = {heap};
    list->SetDescriptorHeaps(1, heaps);
    list->SetComputeRootDescriptorTable(0, heap->GetGPUDescriptorHandleForHeapStart());
    list->Dispatch(1, 1, 1);
    for (UINT mip = 0; mip < kMips; ++mip) {
        for (UINT layer = 0; layer < kLayers; ++layer) {
            const UINT index = mip + layer * kMips;
            const UINT size = kSize >> mip;
            D3D12_TEXTURE_COPY_LOCATION destination = {};
            destination.pResource = readback;
            destination.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            destination.PlacedFootprint.Offset = UINT64{index} * kSlot;
            destination.PlacedFootprint.Footprint = {DXGI_FORMAT_R8G8B8A8_UNORM, size, size, 1,
                                                     kPitch};
            D3D12_TEXTURE_COPY_LOCATION source = {};
            source.pResource = texture;
            source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            source.SubresourceIndex = index;
            list->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
        }
    }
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

    const unsigned char* pixels = nullptr;
    CHECK(
        readback->Map(0, nullptr, reinterpret_cast<void**>(const_cast<unsigned char**>(&pixels))));
    UINT wrong = 0;
    UINT checked = 0;
    for (UINT mip = 0; mip < kMips; ++mip) {
        for (UINT layer = 0; layer < kLayers; ++layer) {
            const UINT size = kSize >> mip;
            const unsigned char* base = pixels + size_t{mip + layer * kMips} * kSlot;
            for (UINT y = 0; y < size; ++y) {
                for (UINT x = 0; x < size; ++x) {
                    const unsigned char* p = base + size_t{y} * kPitch + size_t{x} * 4;
                    unsigned char want[4] = {0, 0, 0, 0}; // never cleared or written: stays zero
                    if (mip == 1 && layer == 2) {
                        want[0] = static_cast<unsigned char>(x * 16);
                        want[1] = static_cast<unsigned char>(y * 16);
                        want[2] = 100;
                        want[3] = 255;
                    } else {
                        int color = -1;
                        if (mip == 0) {
                            color = static_cast<int>(layer);
                        } else if (layer == 1) {
                            color = 3;
                        }
                        if (color >= 0) {
                            for (UINT c = 0; c < 4; ++c) {
                                want[c] = static_cast<unsigned char>(
                                    std::lround(colors[color][c] * 255.0f));
                            }
                        }
                    }
                    ++checked;
                    wrong += std::memcmp(p, want, 4) != 0 ? 1 : 0;
                }
            }
        }
    }
    std::printf("arrayslices: %u of %u pixels wrong\n", wrong, checked);
    readback->Unmap(0, nullptr);

    ME_CloseHandle(fence_event);
    fence->Release();
    list->Release();
    heap->Release();
    rtv_heap->Release();
    readback->Release();
    texture->Release();
    pipeline->Release();
    root_signature->Release();
    signature->Release();
    allocator->Release();
    queue->Release();
    device->Release();
    return wrong == 0 ? 0 : 1;
}
