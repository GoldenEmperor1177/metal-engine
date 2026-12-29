// Stream output from a geometry shader with three streams of points, to three buffers, and the
// sizes each says it holds.
#include <d3d12.h>
#include <dxgi1_4.h>
#include <metal_engine.h>

#include <climits>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "streams_shaders.h"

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

D3D12_RESOURCE_DESC buffer_desc(UINT64 size) {
    D3D12_RESOURCE_DESC d = {};
    d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    d.Width = size;
    d.Height = 1;
    d.DepthOrArraySize = 1;
    d.MipLevels = 1;
    d.SampleDesc.Count = 1;
    d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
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

    D3D12_ROOT_SIGNATURE_DESC root_desc = {};
    const UINT root_flags = 0x40; // stream output
    std::memcpy(&root_desc.Flags, &root_flags, sizeof(root_flags));
    ID3DBlob* blob = nullptr;
    CHECK(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, nullptr));
    ID3D12RootSignature* root = nullptr;
    CHECK(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                      IID_PPV_ARGS(&root)));
    blob->Release();

    // Stream 0 into buffer 0, stream 1 into buffer 1, stream 2 into buffer 2.
    const D3D12_SO_DECLARATION_ENTRY declaration[4] = {{0, "SV_Position", 0, 0, 4, 0},
                                                       {0, "TEXCOORD", 0, 0, 2, 0},
                                                       {1, "TEXCOORD", 1, 0, 4, 1},
                                                       {2, "TEXCOORD", 2, 0, 2, 2}};
    const UINT strides[3] = {24, 16, 8};
    D3D12_GRAPHICS_PIPELINE_STATE_DESC pso_desc = {};
    pso_desc.pRootSignature = root;
    pso_desc.VS = {kStreamsVS, kStreamsVSSize};
    pso_desc.GS = {kStreamsGS, kStreamsGSSize};
    pso_desc.StreamOutput.pSODeclaration = declaration;
    pso_desc.StreamOutput.NumEntries = 4;
    pso_desc.StreamOutput.pBufferStrides = strides;
    pso_desc.StreamOutput.NumStrides = 3;
    pso_desc.StreamOutput.RasterizedStream = D3D12_SO_NO_RASTERIZED_STREAM;
    pso_desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    pso_desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    pso_desc.SampleMask = UINT_MAX;
    pso_desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT;
    pso_desc.SampleDesc.Count = 1;
    ID3D12PipelineState* pipeline = nullptr;
    CHECK(device->CreateGraphicsPipelineState(&pso_desc, IID_PPV_ARGS(&pipeline)));

    D3D12_HEAP_PROPERTIES default_heap = {};
    default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_HEAP_PROPERTIES upload_heap = {};
    upload_heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_HEAP_PROPERTIES readback_heap = {};
    readback_heap.Type = D3D12_HEAP_TYPE_READBACK;

    ID3D12Resource* targets[3] = {};
    const UINT64 target_bytes[3] = {96, 96, 32}; // room for four, six and four records
    for (int i = 0; i < 3; ++i) {
        const D3D12_RESOURCE_DESC desc = buffer_desc(target_bytes[i]);
        CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &desc,
                                              D3D12_RESOURCE_STATE_COMMON, nullptr,
                                              IID_PPV_ARGS(&targets[i])));
    }
    ID3D12Resource* counters = nullptr;
    const D3D12_RESOURCE_DESC counters_desc = buffer_desc(32);
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &counters_desc,
                                          D3D12_RESOURCE_STATE_COMMON, nullptr,
                                          IID_PPV_ARGS(&counters)));
    ID3D12Resource* zero = nullptr;
    CHECK(device->CreateCommittedResource(&upload_heap, D3D12_HEAP_FLAG_NONE, &counters_desc,
                                          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                          IID_PPV_ARGS(&zero)));
    void* mapped = nullptr;
    CHECK(zero->Map(0, nullptr, &mapped));
    std::memset(mapped, 0, 32);
    zero->Unmap(0, nullptr);
    const D3D12_RESOURCE_DESC readback_desc = buffer_desc(1024);
    ID3D12Resource* readback = nullptr;
    CHECK(device->CreateCommittedResource(&readback_heap, D3D12_HEAP_FLAG_NONE, &readback_desc,
                                          D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                          IID_PPV_ARGS(&readback)));

    // Statistics queries of streams 1 and 2: the points written and the points that were needed.
    D3D12_QUERY_HEAP_DESC query_desc = {};
    query_desc.Type = D3D12_QUERY_HEAP_TYPE_SO_STATISTICS;
    query_desc.Count = 2;
    ID3D12QueryHeap* queries = nullptr;
    CHECK(device->CreateQueryHeap(&query_desc, IID_PPV_ARGS(&queries)));
    ID3D12Resource* query_results = nullptr;
    const D3D12_RESOURCE_DESC query_results_desc = buffer_desc(32);
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &query_results_desc,
                                          D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                          IID_PPV_ARGS(&query_results)));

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
    transition(counters, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    list->CopyBufferRegion(counters, 0, zero, 0, 32);
    transition(counters, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_STREAM_OUT);
    for (ID3D12Resource* target : targets) {
        transition(target, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_STREAM_OUT);
    }
    D3D12_STREAM_OUTPUT_BUFFER_VIEW views[3] = {};
    for (int i = 0; i < 3; ++i) {
        views[i].BufferLocation = targets[i]->GetGPUVirtualAddress();
        views[i].SizeInBytes = target_bytes[i];
        views[i].BufferFilledSizeLocation = counters->GetGPUVirtualAddress() + size_t{8} * i;
    }
    list->SetGraphicsRootSignature(root);
    list->SOSetTargets(0, 3, views);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_POINTLIST);
    list->BeginQuery(queries, D3D12_QUERY_TYPE_SO_STATISTICS_STREAM1, 0);
    list->BeginQuery(queries, D3D12_QUERY_TYPE_SO_STATISTICS_STREAM2, 1);
    list->DrawInstanced(3, 1, 0, 0);
    list->EndQuery(queries, D3D12_QUERY_TYPE_SO_STATISTICS_STREAM2, 1);
    list->EndQuery(queries, D3D12_QUERY_TYPE_SO_STATISTICS_STREAM1, 0);
    list->ResolveQueryData(queries, D3D12_QUERY_TYPE_SO_STATISTICS_STREAM1, 0, 1, query_results, 0);
    list->ResolveQueryData(queries, D3D12_QUERY_TYPE_SO_STATISTICS_STREAM2, 1, 1, query_results,
                           16);
    transition(query_results, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
    for (ID3D12Resource* target : targets) {
        transition(target, D3D12_RESOURCE_STATE_STREAM_OUT, D3D12_RESOURCE_STATE_COPY_SOURCE);
    }
    transition(counters, D3D12_RESOURCE_STATE_STREAM_OUT, D3D12_RESOURCE_STATE_COPY_SOURCE);
    list->CopyBufferRegion(readback, 0, targets[0], 0, 96);
    list->CopyBufferRegion(readback, 256, targets[1], 0, 96);
    list->CopyBufferRegion(readback, 512, targets[2], 0, 32);
    list->CopyBufferRegion(readback, 768, counters, 0, 32);
    list->CopyBufferRegion(readback, 896, query_results, 0, 32);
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
    unsigned wrong = 0;
    auto check = [&](bool ok, const char* what, unsigned a = 0) {
        if (!ok) {
            std::printf("streams: %s (%u)\n", what, a);
            ++wrong;
        }
    };
    auto value = [&](size_t at) {
        float v;
        std::memcpy(&v, bytes + at, 4);
        return v;
    };
    for (unsigned i = 0; i < 3; ++i) {
        const float first[6] = {float(i), float(i) + 0.5f, 0.25f, 1.0f, float(i), 10.0f * float(i)};
        for (unsigned c = 0; c < 6; ++c) {
            check(std::fabs(value(size_t{i} * 24 + size_t{c} * 4) - first[c]) < 1e-5f, "stream 0",
                  i * 6 + c);
        }
        for (unsigned k = 0; k < 2; ++k) {
            const float second[4] = {float(i), float(k + 1), 0.0f, 0.0f};
            for (unsigned c = 0; c < 4; ++c) {
                check(std::fabs(value(256 + size_t{i * 2 + k} * 16 + size_t{c} * 4) - second[c]) <
                          1e-5f,
                      "stream 1", (i * 2 + k) * 4 + c);
            }
        }
        check(std::fabs(value(512 + size_t{i} * 8) - 2.0f * float(i)) < 1e-5f &&
                  std::fabs(value(512 + size_t{i} * 8 + 4) - 7.0f) < 1e-5f,
              "stream 2", i);
    }
    unsigned long long filled[3];
    std::memcpy(filled, bytes + 768, sizeof(filled));
    check(filled[0] == 72, "first filled size", (unsigned)filled[0]);
    check(filled[1] == 96, "second filled size", (unsigned)filled[1]);
    check(filled[2] == 24, "third filled size", (unsigned)filled[2]);
    unsigned long long statistics[4];
    std::memcpy(statistics, bytes + 896, sizeof(statistics));
    check(statistics[0] == 6 && statistics[1] == 6, "stream 1 statistics", (unsigned)statistics[0]);
    check(statistics[2] == 3 && statistics[3] == 3, "stream 2 statistics", (unsigned)statistics[2]);
    std::printf("streams: %u values wrong\n", wrong);
    readback->Unmap(0, nullptr);

    ME_CloseHandle(fence_event);
    fence->Release();
    list->Release();
    readback->Release();
    zero->Release();
    query_results->Release();
    queries->Release();
    counters->Release();
    for (ID3D12Resource* target : targets) {
        target->Release();
    }
    pipeline->Release();
    root->Release();
    allocator->Release();
    queue->Release();
    device->Release();
    return wrong == 0 ? 0 : 1;
}
