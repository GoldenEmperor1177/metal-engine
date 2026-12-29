// Fills a buffer with IncrementCounter, then takes part of it back with DecrementCounter, and
// checks the counts and that every value was written once and taken once.
#include <d3d12.h>
#include <dxgi1_4.h>
#include <metal_engine.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#ifdef ME_DXBC
#include "uavcounter_dxbc_shaders.h"
#else
#include "uavcounter_shaders.h"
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

constexpr UINT kFilled = 1024;
constexpr UINT kTaken = 256;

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

    D3D12_DESCRIPTOR_RANGE range = {};
    range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    range.NumDescriptors = 2;
    D3D12_ROOT_PARAMETER parameter = {};
    parameter.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameter.DescriptorTable = {1, &range};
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
    pso.CS = {kUavCounterFill, kUavCounterFillSize};
    ID3D12PipelineState* fill = nullptr;
    CHECK(device->CreateComputePipelineState(&pso, IID_PPV_ARGS(&fill)));
    pso.CS = {kUavCounterDrain, kUavCounterDrainSize};
    ID3D12PipelineState* drain = nullptr;
    CHECK(device->CreateComputePipelineState(&pso, IID_PPV_ARGS(&drain)));

    D3D12_HEAP_PROPERTIES default_heap = {};
    default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_HEAP_PROPERTIES upload_heap = {};
    upload_heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_HEAP_PROPERTIES readback_heap = {};
    readback_heap.Type = D3D12_HEAP_TYPE_READBACK;
    auto buffer = [&](const D3D12_HEAP_PROPERTIES& heap, UINT64 size, D3D12_RESOURCE_FLAGS flags,
                      ID3D12Resource** out) {
        const D3D12_RESOURCE_DESC d = buffer_desc(size, flags);
        // D3D12 wants upload resources in GENERIC_READ and readback ones in COPY_DEST.
        const D3D12_RESOURCE_STATES state =
            heap.Type == D3D12_HEAP_TYPE_UPLOAD     ? D3D12_RESOURCE_STATE_GENERIC_READ
            : heap.Type == D3D12_HEAP_TYPE_READBACK ? D3D12_RESOURCE_STATE_COPY_DEST
                                                    : D3D12_RESOURCE_STATE_COMMON;
        return device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, state, nullptr,
                                               IID_PPV_ARGS(out));
    };
    ID3D12Resource* values = nullptr;
    CHECK(buffer(default_heap, UINT64{kFilled} * 4, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                 &values));
    ID3D12Resource* taken = nullptr;
    CHECK(buffer(default_heap, UINT64{kTaken} * 4, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                 &taken));
    // The counter sits at a 4096 byte offset, to prove the offset is honored.
    ID3D12Resource* counter = nullptr;
    CHECK(buffer(default_heap, 8192, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, &counter));
    ID3D12Resource* zero = nullptr;
    CHECK(buffer(upload_heap, 4, D3D12_RESOURCE_FLAG_NONE, &zero));
    void* mapped = nullptr;
    CHECK(zero->Map(0, nullptr, &mapped));
    std::memset(mapped, 0, 4);
    zero->Unmap(0, nullptr);
    // Readback: the filled values, the taken values, the count after filling, the count at the end.
    const UINT64 taken_at = UINT64{kFilled} * 4;
    const UINT64 counts_at = taken_at + UINT64{kTaken} * 4;
    ID3D12Resource* readback = nullptr;
    CHECK(buffer(readback_heap, counts_at + 8, D3D12_RESOURCE_FLAG_NONE, &readback));

    D3D12_DESCRIPTOR_HEAP_DESC heap_desc = {};
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heap_desc.NumDescriptors = 2;
    heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    ID3D12DescriptorHeap* heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&heap)));
    D3D12_CPU_DESCRIPTOR_HANDLE slot = heap->GetCPUDescriptorHandleForHeapStart();
    D3D12_UNORDERED_ACCESS_VIEW_DESC view = {};
    view.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
    view.Buffer.NumElements = kFilled;
    view.Buffer.StructureByteStride = 4;
    view.Buffer.CounterOffsetInBytes = D3D12_UAV_COUNTER_PLACEMENT_ALIGNMENT;
    device->CreateUnorderedAccessView(values, counter, &view, slot);
    slot.ptr += device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    view.Buffer.NumElements = kTaken;
    view.Buffer.CounterOffsetInBytes = 0;
    device->CreateUnorderedAccessView(taken, nullptr, &view, slot);

    ID3D12GraphicsCommandList* list = nullptr;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, fill,
                                    IID_PPV_ARGS(&list)));
    list->CopyBufferRegion(counter, D3D12_UAV_COUNTER_PLACEMENT_ALIGNMENT, zero, 0, 4);
    list->SetComputeRootSignature(root);
    ID3D12DescriptorHeap* heaps[] = {heap};
    list->SetDescriptorHeaps(1, heaps);
    list->SetComputeRootDescriptorTable(0, heap->GetGPUDescriptorHandleForHeapStart());
    list->Dispatch(kFilled / 64, 1, 1);
    list->CopyBufferRegion(readback, counts_at, counter, D3D12_UAV_COUNTER_PLACEMENT_ALIGNMENT, 4);
    list->SetPipelineState(drain);
    list->Dispatch(kTaken / 64, 1, 1);
    list->CopyBufferRegion(readback, 0, values, 0, UINT64{kFilled} * 4);
    list->CopyBufferRegion(readback, taken_at, taken, 0, UINT64{kTaken} * 4);
    list->CopyBufferRegion(readback, counts_at + 4, counter, D3D12_UAV_COUNTER_PLACEMENT_ALIGNMENT,
                           4);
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
    auto word = [&](UINT64 offset) {
        uint32_t v;
        std::memcpy(&v, bytes + offset, 4);
        return v;
    };
    UINT wrong = 0;
    // Every thread number appears once among the filled values (value = number * 3 + 1).
    std::vector<int> written(kFilled, 0);
    for (UINT i = 0; i < kFilled; ++i) {
        const uint32_t v = word(UINT64{i} * 4);
        if (v % 3 != 1 || v / 3 >= kFilled || written[v / 3]++ != 0) {
            ++wrong;
        }
    }
    // The values taken are exactly those in the last kTaken slots, each once.
    std::vector<int> expected(kFilled, 0);
    for (UINT i = kFilled - kTaken; i < kFilled; ++i) {
        const uint32_t v = word(UINT64{i} * 4);
        if (v / 3 < kFilled) {
            expected[v / 3] = 1;
        }
    }
    for (UINT i = 0; i < kTaken; ++i) {
        const uint32_t v = word(taken_at + UINT64{i} * 4);
        if (v % 3 != 1 || v / 3 >= kFilled || expected[v / 3]-- != 1) {
            ++wrong;
        }
    }
    const uint32_t after_fill = word(counts_at);
    const uint32_t after_drain = word(counts_at + 4);
    wrong += after_fill == kFilled ? 0 : 1;
    wrong += after_drain == kFilled - kTaken ? 0 : 1;
    std::printf("uavcounter: %u of %u checks wrong (count %u after filling, %u after taking)\n",
                wrong, kFilled + kTaken + 2, after_fill, after_drain);
    readback->Unmap(0, nullptr);

    ME_CloseHandle(fence_event);
    fence->Release();
    list->Release();
    heap->Release();
    readback->Release();
    zero->Release();
    counter->Release();
    taken->Release();
    values->Release();
    drain->Release();
    fill->Release();
    root->Release();
    allocator->Release();
    queue->Release();
    device->Release();
    return wrong == 0 ? 0 : 1;
}
