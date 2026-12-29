// Shader bindings in several register spaces, with the values read back.
#include <d3d12.h>
#include <dxgi1_4.h>
#include <metal_engine.h>

#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

#ifdef ME_DXBC
#include "spaces_dxbc_shaders.h"
#else
#include "spaces_shaders.h"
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

constexpr UINT kValues = 8;
constexpr UINT kArray = 3; // textures in the array with no upper bound
constexpr UINT kBytes = kValues * 4;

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
    ranges[0] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 3, 0};
    ranges[1] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 4, 1};
    // Textures with no upper bound, in a space of their own; the table starts after the two above.
    D3D12_DESCRIPTOR_RANGE array_range = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, UINT_MAX, 0, 7, 0};
    D3D12_ROOT_PARAMETER parameters[6] = {};
    parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameters[0].Constants = {0, 0, 1};
    parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameters[1].Constants = {0, 1, 1};
    parameters[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    parameters[2].Descriptor = {0, 2};
    parameters[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameters[3].DescriptorTable = {2, ranges};
    parameters[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    parameters[4].Descriptor = {0, 6};
    parameters[5].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameters[5].DescriptorTable = {1, &array_range};
    D3D12_STATIC_SAMPLER_DESC static_sampler = {};
    static_sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    static_sampler.AddressU = static_sampler.AddressV = static_sampler.AddressW =
        D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    static_sampler.MaxLOD = D3D12_FLOAT32_MAX;
    static_sampler.RegisterSpace = 5;
    D3D12_ROOT_SIGNATURE_DESC root_desc = {};
    root_desc.NumParameters = 6;
    root_desc.pParameters = parameters;
    root_desc.NumStaticSamplers = 1;
    root_desc.pStaticSamplers = &static_sampler;
    ID3DBlob* blob = nullptr;
    CHECK(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, nullptr));
    ID3D12RootSignature* root = nullptr;
    CHECK(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                      IID_PPV_ARGS(&root)));
    blob->Release();
    D3D12_COMPUTE_PIPELINE_STATE_DESC pso = {};
    pso.pRootSignature = root;
    pso.CS = {kSpacesCS, kSpacesCSSize};
    ID3D12PipelineState* pipeline = nullptr;
    CHECK(device->CreateComputePipelineState(&pso, IID_PPV_ARGS(&pipeline)));

    D3D12_HEAP_PROPERTIES default_heap = {};
    default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_HEAP_PROPERTIES upload_heap = {};
    upload_heap.Type = D3D12_HEAP_TYPE_UPLOAD;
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
    ID3D12Resource* texture = nullptr;
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &texture_desc,
                                          D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr,
                                          IID_PPV_ARGS(&texture)));
    const D3D12_RESOURCE_DESC source_desc = buffer_desc(64, D3D12_RESOURCE_FLAG_NONE);
    ID3D12Resource* source = nullptr;
    CHECK(device->CreateCommittedResource(&upload_heap, D3D12_HEAP_FLAG_NONE, &source_desc,
                                          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                          IID_PPV_ARGS(&source)));
    void* mapped = nullptr;
    CHECK(source->Map(0, nullptr, &mapped));
    const float numbers[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    std::memcpy(mapped, numbers, sizeof(numbers));
    source->Unmap(0, nullptr);
    const D3D12_RESOURCE_DESC output_desc =
        buffer_desc(kBytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    ID3D12Resource* output = nullptr;
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &output_desc,
                                          D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr,
                                          IID_PPV_ARGS(&output)));
    const D3D12_RESOURCE_DESC readback_desc = buffer_desc(kBytes, D3D12_RESOURCE_FLAG_NONE);
    ID3D12Resource* readback = nullptr;
    CHECK(device->CreateCommittedResource(&readback_heap, D3D12_HEAP_FLAG_NONE, &readback_desc,
                                          D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                          IID_PPV_ARGS(&readback)));

    D3D12_DESCRIPTOR_HEAP_DESC heap_desc = {};
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heap_desc.NumDescriptors = 2 + kArray;
    heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    ID3D12DescriptorHeap* heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&heap)));
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    heap_desc.NumDescriptors = 1 + kArray;
    heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
    ID3D12DescriptorHeap* rtv_heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&rtv_heap)));
    D3D12_SHADER_RESOURCE_VIEW_DESC buffer_srv = {};
    buffer_srv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    buffer_srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    buffer_srv.Buffer.FirstElement = 4; // so that this view and the root one differ
    buffer_srv.Buffer.NumElements = 8;
    buffer_srv.Buffer.StructureByteStride = 4;
    D3D12_CPU_DESCRIPTOR_HANDLE view = heap->GetCPUDescriptorHandleForHeapStart();
    device->CreateShaderResourceView(source, &buffer_srv, view);
    view.ptr += device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    device->CreateShaderResourceView(texture, nullptr, view);
    const D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtv_heap->GetCPUDescriptorHandleForHeapStart();
    device->CreateRenderTargetView(texture, nullptr, rtv);
    const UINT rtv_step = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    const UINT srv_step =
        device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    ID3D12Resource* array_textures[kArray] = {};
    D3D12_CPU_DESCRIPTOR_HANDLE array_rtvs[kArray] = {};
    for (UINT i = 0; i < kArray; ++i) {
        CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &texture_desc,
                                              D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr,
                                              IID_PPV_ARGS(&array_textures[i])));
        array_rtvs[i] = {rtv.ptr + size_t{i + 1} * rtv_step};
        device->CreateRenderTargetView(array_textures[i], nullptr, array_rtvs[i]);
        device->CreateShaderResourceView(array_textures[i], nullptr,
                                         {view.ptr + size_t{i + 1} * srv_step});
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
    const float clear[4] = {0.2f, 0.6f, 0.0f, 1.0f};
    list->ClearRenderTargetView(rtv, clear, 0, nullptr);
    transition(texture, D3D12_RESOURCE_STATE_RENDER_TARGET,
               D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    // The first of the array is red, the last one green.
    const float array_colors[kArray][4] = {{0.4f, 0, 0, 1}, {0, 0, 0.5f, 1}, {0, 0.8f, 0, 1}};
    for (UINT i = 0; i < kArray; ++i) {
        list->ClearRenderTargetView(array_rtvs[i], array_colors[i], 0, nullptr);
        transition(array_textures[i], D3D12_RESOURCE_STATE_RENDER_TARGET,
                   D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }
    list->SetComputeRootSignature(root);
    ID3D12DescriptorHeap* heaps[] = {heap};
    list->SetDescriptorHeaps(1, heaps);
    const float one = 11.0f;
    const float two = 22.0f;
    list->SetComputeRoot32BitConstants(0, 1, &one, 0);
    list->SetComputeRoot32BitConstants(1, 1, &two, 0);
    list->SetComputeRootShaderResourceView(2, source->GetGPUVirtualAddress());
    list->SetComputeRootDescriptorTable(3, heap->GetGPUDescriptorHandleForHeapStart());
    list->SetComputeRootUnorderedAccessView(4, output->GetGPUVirtualAddress());
    D3D12_GPU_DESCRIPTOR_HANDLE array_start = heap->GetGPUDescriptorHandleForHeapStart();
    array_start.ptr += size_t{2} * srv_step;
    list->SetComputeRootDescriptorTable(5, array_start);
    list->Dispatch(1, 1, 1);
    transition(output, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    list->CopyBufferRegion(readback, 0, output, 0, kBytes);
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
    // Eight bits hold 0.2 and 0.6 as 51 and 153 over 255.
    const float expected[kValues] = {
        11.0f,           22.0f,           2.0f,           7.0f, 51.0f / 255.0f,
        153.0f / 255.0f, 102.0f / 255.0f, 204.0f / 255.0f};
    UINT wrong = 0;
    for (UINT i = 0; i < kValues; ++i) {
        float v;
        std::memcpy(&v, bytes + size_t{i} * 4, 4);
        if (std::fabs(v - expected[i]) > 0.01f) {
            std::printf("spaces: value %u is %f, expected %f\n", i, v, expected[i]);
            ++wrong;
        }
    }
    std::printf("spaces: %u of %u values wrong\n", wrong, kValues);
    readback->Unmap(0, nullptr);

    ME_CloseHandle(fence_event);
    fence->Release();
    list->Release();
    for (ID3D12Resource* t : array_textures) {
        t->Release();
    }
    rtv_heap->Release();
    heap->Release();
    readback->Release();
    output->Release();
    source->Release();
    texture->Release();
    pipeline->Release();
    root->Release();
    allocator->Release();
    queue->Release();
    device->Release();
    return wrong == 0 ? 0 : 1;
}
