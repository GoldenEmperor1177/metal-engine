// Arrays of constant buffers and samplers in descriptor tables, with the values read back.
#include <d3d12.h>
#include <dxgi1_4.h>
#include <metal_engine.h>

#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "resourcearrays_shaders.h"

#define CHECK(expr)                                                                                \
    do {                                                                                           \
        const HRESULT hr_ = (expr);                                                                \
        if (FAILED(hr_)) {                                                                         \
            std::fprintf(stderr, "%s failed: 0x%08x\n", #expr, (unsigned)hr_);                     \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)

namespace {

constexpr UINT kValues = 9;
constexpr UINT kBuffers = 3;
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
    if (!ME_GpuIsAppleSilicon()) {
        std::printf(
            "resourcearrays: this GPU has no a transparent black border, nothing to check\n");
        return 0;
    }
    ID3D12Device* device = nullptr;
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)));
    D3D12_COMMAND_QUEUE_DESC queue_desc = {};
    ID3D12CommandQueue* queue = nullptr;
    CHECK(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)));
    ID3D12CommandAllocator* allocator = nullptr;
    CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)));

    D3D12_DESCRIPTOR_RANGE cbv_range = {D3D12_DESCRIPTOR_RANGE_TYPE_CBV, kBuffers, 1, 0, 0};
    D3D12_DESCRIPTOR_RANGE srv_range = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, 0};
    D3D12_DESCRIPTOR_RANGE sampler_range = {D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, 2, 0, 0, 0};
    D3D12_DESCRIPTOR_RANGE buffer_range = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, kBuffers, 1, 0, 0};
    D3D12_DESCRIPTOR_RANGE scratch_range = {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 2, 1, 0, 0};
    D3D12_ROOT_PARAMETER parameters[7] = {};
    parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameters[0].Constants = {0, 0, 1};
    parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameters[1].DescriptorTable = {1, &cbv_range};
    parameters[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameters[2].DescriptorTable = {1, &srv_range};
    parameters[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameters[3].DescriptorTable = {1, &sampler_range};
    parameters[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    parameters[4].Descriptor = {0, 0};
    parameters[5].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameters[5].DescriptorTable = {1, &buffer_range};
    parameters[6].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameters[6].DescriptorTable = {1, &scratch_range};
    D3D12_ROOT_SIGNATURE_DESC root_desc = {};
    root_desc.NumParameters = 7;
    root_desc.pParameters = parameters;
    ID3DBlob* blob = nullptr;
    CHECK(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, nullptr));
    ID3D12RootSignature* root = nullptr;
    CHECK(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                      IID_PPV_ARGS(&root)));
    blob->Release();
    D3D12_COMPUTE_PIPELINE_STATE_DESC pso = {};
    pso.pRootSignature = root;
    pso.CS = {kResourceArraysCS, kResourceArraysCSSize};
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
    // Three constant buffers of 256 bytes, each holding a vector at its start.
    const D3D12_RESOURCE_DESC constants_desc = buffer_desc(256, D3D12_RESOURCE_FLAG_NONE);
    ID3D12Resource* constants[kBuffers] = {};
    for (UINT i = 0; i < kBuffers; ++i) {
        CHECK(device->CreateCommittedResource(&upload_heap, D3D12_HEAP_FLAG_NONE, &constants_desc,
                                              D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                              IID_PPV_ARGS(&constants[i])));
        void* mapped = nullptr;
        CHECK(constants[i]->Map(0, nullptr, &mapped));
        const float vector[4] = {10.0f * float(i + 1), float(i + 1), 0.0f, 0.0f};
        std::memcpy(mapped, vector, sizeof(vector));
        constants[i]->Unmap(0, nullptr);
    }
    // Three buffers of floats: the first holds 1, 2, 3, the second 4, 5, 6 and so on.
    const D3D12_RESOURCE_DESC numbers_desc = buffer_desc(64, D3D12_RESOURCE_FLAG_NONE);
    ID3D12Resource* numbers[kBuffers] = {};
    for (UINT i = 0; i < kBuffers; ++i) {
        CHECK(device->CreateCommittedResource(&upload_heap, D3D12_HEAP_FLAG_NONE, &numbers_desc,
                                              D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                              IID_PPV_ARGS(&numbers[i])));
        void* mapped = nullptr;
        CHECK(numbers[i]->Map(0, nullptr, &mapped));
        const float values[3] = {float(3 * i + 1), float(3 * i + 2), float(3 * i + 3)};
        std::memcpy(mapped, values, sizeof(values));
        numbers[i]->Unmap(0, nullptr);
    }
    const D3D12_RESOURCE_DESC scratch_desc =
        buffer_desc(16, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    ID3D12Resource* scratch[2] = {};
    for (ID3D12Resource*& buffer : scratch) {
        CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &scratch_desc,
                                              D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr,
                                              IID_PPV_ARGS(&buffer)));
    }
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
    heap_desc.NumDescriptors = 2 * kBuffers + 3;
    heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    ID3D12DescriptorHeap* heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&heap)));
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER;
    heap_desc.NumDescriptors = 2;
    ID3D12DescriptorHeap* sampler_heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&sampler_heap)));
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    heap_desc.NumDescriptors = 1;
    heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
    ID3D12DescriptorHeap* rtv_heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&rtv_heap)));
    const UINT srv_step =
        device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    const UINT sampler_step =
        device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
    D3D12_CPU_DESCRIPTOR_HANDLE view = heap->GetCPUDescriptorHandleForHeapStart();
    for (UINT i = 0; i < kBuffers; ++i) {
        D3D12_CONSTANT_BUFFER_VIEW_DESC cbv = {constants[i]->GetGPUVirtualAddress(), 256};
        device->CreateConstantBufferView(&cbv, view);
        view.ptr += srv_step;
    }
    device->CreateShaderResourceView(texture, nullptr, view);
    for (UINT i = 0; i < kBuffers; ++i) {
        view.ptr += srv_step;
        D3D12_SHADER_RESOURCE_VIEW_DESC buffer_srv = {};
        buffer_srv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        buffer_srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        buffer_srv.Buffer.NumElements = 3;
        buffer_srv.Buffer.StructureByteStride = 4;
        device->CreateShaderResourceView(numbers[i], &buffer_srv, view);
    }
    for (ID3D12Resource* buffer : scratch) {
        view.ptr += srv_step;
        D3D12_UNORDERED_ACCESS_VIEW_DESC uav = {};
        uav.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
        uav.Buffer.NumElements = 4;
        uav.Buffer.StructureByteStride = 4;
        device->CreateUnorderedAccessView(buffer, nullptr, &uav, view);
    }
    D3D12_CPU_DESCRIPTOR_HANDLE sampler_handle = sampler_heap->GetCPUDescriptorHandleForHeapStart();
    D3D12_SAMPLER_DESC sampler = {};
    sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.MaxLOD = D3D12_FLOAT32_MAX;
    device->CreateSampler(&sampler, sampler_handle);
    sampler_handle.ptr += sampler_step;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_BORDER;
    device->CreateSampler(&sampler, sampler_handle);
    const D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtv_heap->GetCPUDescriptorHandleForHeapStart();
    device->CreateRenderTargetView(texture, nullptr, rtv);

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
    const float clear[4] = {0.6f, 0.2f, 0.0f, 1.0f};
    list->ClearRenderTargetView(rtv, clear, 0, nullptr);
    transition(texture, D3D12_RESOURCE_STATE_RENDER_TARGET,
               D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    list->SetComputeRootSignature(root);
    ID3D12DescriptorHeap* heaps[] = {heap, sampler_heap};
    list->SetDescriptorHeaps(2, heaps);
    const UINT choice = 2;
    list->SetComputeRoot32BitConstants(0, 1, &choice, 0);
    D3D12_GPU_DESCRIPTOR_HANDLE start = heap->GetGPUDescriptorHandleForHeapStart();
    list->SetComputeRootDescriptorTable(1, start);
    start.ptr += size_t{kBuffers} * srv_step;
    list->SetComputeRootDescriptorTable(2, start);
    start.ptr += srv_step;
    list->SetComputeRootDescriptorTable(5, start);
    start.ptr += size_t{kBuffers} * srv_step;
    list->SetComputeRootDescriptorTable(6, start);
    list->SetComputeRootDescriptorTable(3, sampler_heap->GetGPUDescriptorHandleForHeapStart());
    list->SetComputeRootUnorderedAccessView(4, output->GetGPUVirtualAddress());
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
    // Eight bits hold 0.6 as 153 over 255. Index 2 picks the third buffer and the first sampler.
    const float color = 153.0f / 255.0f;
    const float expected[kValues] = {30.0f, 3.0f, color,       0.0f, color,
                                     0.0f,  8.0f, 1.0f + 6.0f, 9.0f};
    UINT wrong = 0;
    for (UINT i = 0; i < kValues; ++i) {
        float v;
        std::memcpy(&v, bytes + size_t{i} * 4, 4);
        if (std::fabs(v - expected[i]) > 0.01f) {
            std::printf("resourcearrays: value %u is %f, expected %f\n", i, v, expected[i]);
            ++wrong;
        }
    }
    std::printf("resourcearrays: %u of %u values wrong\n", wrong, kValues);
    readback->Unmap(0, nullptr);

    ME_CloseHandle(fence_event);
    fence->Release();
    list->Release();
    rtv_heap->Release();
    sampler_heap->Release();
    heap->Release();
    readback->Release();
    output->Release();
    for (ID3D12Resource* c : constants) {
        c->Release();
    }
    for (ID3D12Resource* b : scratch) {
        b->Release();
    }
    for (ID3D12Resource* n : numbers) {
        n->Release();
    }
    texture->Release();
    pipeline->Release();
    root->Release();
    allocator->Release();
    queue->Release();
    device->Release();
    return wrong == 0 ? 0 : 1;
}
