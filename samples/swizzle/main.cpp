// Component mapping: four views of one texture that reorder, force and repeat its components.
#include <d3d12.h>
#include <dxgi1_4.h>
#include <metal_engine.h>

#include <cmath>
#include <cstdio>
#include <cstring>

#ifdef ME_DXBC
#include "swizzle_dxbc_shaders.h"
#else
#include "swizzle_shaders.h"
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

constexpr UINT kValues = 16;

void print_diagnostic(const char* message) {
    std::fprintf(stderr, "metal-engine: %s\n", message);
}

D3D12_RESOURCE_DESC buffer_desc(UINT64 size, D3D12_RESOURCE_FLAGS flags) {
    D3D12_RESOURCE_DESC d = {};
    d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    d.Width = size;
    d.Height = 1;
    d.DepthOrArraySize = 1;
    d.MipLevels = 1;
    d.SampleDesc.Count = 1;
    d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    d.Flags = flags;
    return d;
}

} // namespace

int main() {
    ME_SetLogCallback(print_diagnostic);
    ID3D12Device* device = nullptr;
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)));
    D3D12_COMMAND_QUEUE_DESC queue_desc = {};
    ID3D12CommandQueue* queue = nullptr;
    CHECK(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)));
    ID3D12CommandAllocator* allocator = nullptr;
    CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)));

    D3D12_DESCRIPTOR_RANGE ranges[2] = {};
    ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    ranges[0].NumDescriptors = 4;
    ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    ranges[1].NumDescriptors = 1;
    ranges[1].OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;
    D3D12_ROOT_PARAMETER parameter = {};
    parameter.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameter.DescriptorTable = {2, ranges};
    D3D12_ROOT_SIGNATURE_DESC root_desc = {};
    root_desc.NumParameters = 1;
    root_desc.pParameters = &parameter;
    ID3DBlob* blob = nullptr;
    CHECK(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, nullptr));
    ID3D12RootSignature* root = nullptr;
    CHECK(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                      IID_PPV_ARGS(&root)));
    blob->Release();
    D3D12_COMPUTE_PIPELINE_STATE_DESC pso = {};
    pso.pRootSignature = root;
    pso.CS = {kSwizzleCS, kSwizzleCSSize};
    ID3D12PipelineState* pipeline = nullptr;
    CHECK(device->CreateComputePipelineState(&pso, IID_PPV_ARGS(&pipeline)));

    D3D12_HEAP_PROPERTIES default_heap = {};
    default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_HEAP_PROPERTIES readback_heap = {};
    readback_heap.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC texture_desc = {};
    texture_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    texture_desc.Width = 4;
    texture_desc.Height = 4;
    texture_desc.DepthOrArraySize = 1;
    texture_desc.MipLevels = 1;
    texture_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    texture_desc.SampleDesc.Count = 1;
    texture_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    ID3D12Resource* color = nullptr;
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &texture_desc,
                                          D3D12_RESOURCE_STATE_COMMON, nullptr,
                                          IID_PPV_ARGS(&color)));
    const D3D12_RESOURCE_DESC output_desc =
        buffer_desc(UINT64{kValues} * 4, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    ID3D12Resource* output = nullptr;
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &output_desc,
                                          D3D12_RESOURCE_STATE_COMMON, nullptr,
                                          IID_PPV_ARGS(&output)));
    const D3D12_RESOURCE_DESC readback_desc =
        buffer_desc(UINT64{kValues} * 4, D3D12_RESOURCE_FLAG_NONE);
    ID3D12Resource* readback = nullptr;
    CHECK(device->CreateCommittedResource(&readback_heap, D3D12_HEAP_FLAG_NONE, &readback_desc,
                                          D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                          IID_PPV_ARGS(&readback)));

    D3D12_DESCRIPTOR_HEAP_DESC heap_desc = {};
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    heap_desc.NumDescriptors = 1;
    ID3D12DescriptorHeap* rtv_heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&rtv_heap)));
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heap_desc.NumDescriptors = 5;
    heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    ID3D12DescriptorHeap* heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&heap)));

    const D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtv_heap->GetCPUDescriptorHandleForHeapStart();
    device->CreateRenderTargetView(color, nullptr, rtv);

    // Component sources: the texel's own channel, or a forced zero or one.
    const UINT mappings[4] = {D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
                              D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(
                                  D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_2,
                                  D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_1,
                                  D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_0,
                                  D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_3),
                              D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(
                                  D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_3,
                                  D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_0,
                                  D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_1,
                                  D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_0),
                              D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(
                                  D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_0,
                                  D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_0,
                                  D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_0,
                                  D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_0)};
    const UINT step =
        device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    D3D12_CPU_DESCRIPTOR_HANDLE slot = heap->GetCPUDescriptorHandleForHeapStart();
    for (int i = 0; i < 4; ++i) {
        D3D12_SHADER_RESOURCE_VIEW_DESC srv = {};
        srv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        srv.Shader4ComponentMapping = mappings[i];
        srv.Texture2D.MipLevels = 1;
        device->CreateShaderResourceView(color, &srv, slot);
        slot.ptr += step;
    }
    D3D12_UNORDERED_ACCESS_VIEW_DESC uav = {};
    uav.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
    uav.Buffer.NumElements = kValues;
    uav.Buffer.StructureByteStride = 4;
    device->CreateUnorderedAccessView(output, nullptr, &uav, slot);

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
    transition(color, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_RENDER_TARGET);
    transition(output, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    const float texel[4] = {0.2f, 0.4f, 0.6f, 0.8f};
    list->ClearRenderTargetView(rtv, texel, 0, nullptr);
    transition(color, D3D12_RESOURCE_STATE_RENDER_TARGET,
               D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    list->SetComputeRootSignature(root);
    ID3D12DescriptorHeap* heaps[] = {heap};
    list->SetDescriptorHeaps(1, heaps);
    list->SetComputeRootDescriptorTable(0, heap->GetGPUDescriptorHandleForHeapStart());
    list->Dispatch(1, 1, 1);
    transition(output, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    list->CopyBufferRegion(readback, 0, output, 0, UINT64{kValues} * 4);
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

    const unsigned char* bytes = nullptr;
    CHECK(readback->Map(0, nullptr, reinterpret_cast<void**>(const_cast<unsigned char**>(&bytes))));
    // 0.2, 0.4, 0.6 and 0.8 are stored in eight bits and read back as 51, 102, 153 and 204 over
    // 255.
    const float expected[kValues] = {0.2f, 0.4f, 0.6f, 0.8f, 0.6f, 0.4f, 0.2f, 0.8f,
                                     0.8f, 0.0f, 1.0f, 0.2f, 0.2f, 0.2f, 0.2f, 0.2f};
    UINT wrong = 0;
    for (UINT i = 0; i < kValues; ++i) {
        float v;
        std::memcpy(&v, bytes + size_t{i} * 4, 4);
        wrong += std::fabs(v - expected[i]) < 0.002f ? 0 : 1;
    }
    std::printf("swizzle: %u of %u values wrong\n", wrong, kValues);
    readback->Unmap(0, nullptr);

    ME_CloseHandle(fence_event);
    fence->Release();
    list->Release();
    heap->Release();
    rtv_heap->Release();
    readback->Release();
    output->Release();
    color->Release();
    pipeline->Release();
    root->Release();
    allocator->Release();
    queue->Release();
    device->Release();
    return wrong == 0 ? 0 : 1;
}
