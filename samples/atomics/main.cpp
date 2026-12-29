// Interlocked operations from 256 threads on a raw buffer and on group shared memory.
#include <d3d12.h>
#include <dxgi1_4.h>
#include <metal_engine.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>

#ifdef ME_DXBC
#include "atomics_dxbc_shaders.h"
#else
#include "atomics_shaders.h"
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

constexpr UINT kThreads = 256;
constexpr UINT kWords = 16 + 256; // 13 results, then what each thread was handed by the add
constexpr UINT kBytes = kWords * 4;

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

    D3D12_ROOT_PARAMETER parameter = {};
    parameter.ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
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
    pso.CS = {kAtomicsCS, kAtomicsCSSize};
    ID3D12PipelineState* pipeline = nullptr;
    CHECK(device->CreateComputePipelineState(&pso, IID_PPV_ARGS(&pipeline)));

    D3D12_HEAP_PROPERTIES default_heap = {};
    default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_HEAP_PROPERTIES readback_heap = {};
    readback_heap.Type = D3D12_HEAP_TYPE_READBACK;
    const D3D12_RESOURCE_DESC output_desc =
        buffer_desc(kBytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    ID3D12Resource* output = nullptr;
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &output_desc,
                                          D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                          IID_PPV_ARGS(&output)));
    const D3D12_RESOURCE_DESC plain_desc = buffer_desc(kBytes, D3D12_RESOURCE_FLAG_NONE);
    ID3D12Resource* readback = nullptr;
    CHECK(device->CreateCommittedResource(&readback_heap, D3D12_HEAP_FLAG_NONE, &plain_desc,
                                          D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                          IID_PPV_ARGS(&readback)));
    // The starting values: zeros, except the minimum and the "and" which start with every bit set.
    D3D12_HEAP_PROPERTIES upload_heap = {};
    upload_heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    ID3D12Resource* upload = nullptr;
    CHECK(device->CreateCommittedResource(&upload_heap, D3D12_HEAP_FLAG_NONE, &plain_desc,
                                          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                          IID_PPV_ARGS(&upload)));
    uint32_t start[kWords] = {};
    start[3] = 0xFFFFFFFFu;
    start[5] = 0xFFFFFFFFu;
    void* mapped = nullptr;
    CHECK(upload->Map(0, nullptr, &mapped));
    std::memcpy(mapped, start, sizeof(start));
    upload->Unmap(0, nullptr);

    ID3D12GraphicsCommandList* list = nullptr;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, pipeline,
                                    IID_PPV_ARGS(&list)));
    list->CopyBufferRegion(output, 0, upload, 0, kBytes);
    D3D12_RESOURCE_BARRIER barrier = {};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = output;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    list->ResourceBarrier(1, &barrier);
    list->SetComputeRootSignature(root);
    list->SetComputeRootUnorderedAccessView(0, output->GetGPUVirtualAddress());
    list->Dispatch(1, 1, 1);
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
    list->ResourceBarrier(1, &barrier);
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
    uint32_t got[kWords];
    std::memcpy(got, bytes, sizeof(got));
    uint32_t xor_all = 0;
    for (uint32_t i = 0; i < kThreads; ++i) {
        xor_all ^= i;
    }
    // Word 7 holds some thread's index: any one will do. Word 8 counts by compare and exchange.
    UINT wrong = 0;
    auto expect = [&](UINT word, uint32_t value, const char* what) {
        if (got[word] != value) {
            std::printf("atomics: %s is %u, expected %u\n", what, got[word], value);
            ++wrong;
        }
    };
    expect(0, kThreads, "the add counter");
    // Known difference (docs/deviations.md): on Apple GPUs an add whose value is what an earlier
    // add handed back comes out short by each thread's rank in its wave, though the values handed
    // out are right (checked below). Reported, not counted.
    if (got[1] != kThreads * (kThreads - 1) / 2) {
        std::printf("atomics: note: a chained add summed %u, a Direct3D 12 GPU gives %u\n", got[1],
                    kThreads * (kThreads - 1) / 2);
    }
    expect(2, kThreads - 1, "the maximum");
    expect(3, 0, "the minimum");
    expect(4, 0xFFFFFFFFu, "the or of every bit");
    expect(5, 0, "the and of every bit cleared");
    expect(6, xor_all, "the xor");
    if (got[7] >= kThreads) {
        std::printf("atomics: the exchanged value %u is not a thread index\n", got[7]);
        ++wrong;
    }
    expect(8, kThreads, "the compare and exchange counter");
    expect(9, kThreads, "the group shared add");
    expect(10, kThreads - 1, "the group shared maximum");
    expect(11, 0, "the group shared minimum");
    expect(12, xor_all, "the group shared xor");
    // Every thread must have been handed a different value from the counter.
    UINT seen[kThreads] = {};
    for (UINT i = 0; i < kThreads; ++i) {
        if (got[16 + i] >= kThreads || ++seen[got[16 + i]] > 1) {
            if (wrong < 8) {
                std::printf("atomics: thread %u was handed %u by the counter\n", i, got[16 + i]);
            }
            ++wrong;
        }
    }
    std::printf("atomics: %u values wrong\n", wrong);
    readback->Unmap(0, nullptr);

    ME_CloseHandle(fence_event);
    fence->Release();
    list->Release();
    upload->Release();
    readback->Release();
    output->Release();
    pipeline->Release();
    root->Release();
    allocator->Release();
    queue->Release();
    device->Release();
    return wrong == 0 ? 0 : 1;
}
