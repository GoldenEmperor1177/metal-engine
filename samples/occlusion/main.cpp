// Occlusion queries and predication. A blue wall covers the left half of the picture. Three queries
// count what would be seen of rectangles behind it: a full-screen one (2048 of 4096 samples), one
// wholly behind the wall (0, as a binary query) and one beside it (1, as a binary query). Then
// four rectangles are drawn under predication on values the program wrote, two of which run.
#include <d3d12.h>
#include <dxgi1_4.h>
#include <metal_engine.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#ifdef ME_DXBC
#include "occlusion_dxbc_shaders.h"
#else
#include "occlusion_shaders.h"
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

constexpr UINT kSize = 64;
constexpr UINT kPitch = kSize * 4;

struct Quad {
    float left, bottom, right, top;
    float depth;
    float red, green, blue;
};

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

    D3D12_ROOT_PARAMETER parameter = {};
    parameter.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameter.Constants.Num32BitValues = 8;
    D3D12_ROOT_SIGNATURE_DESC root_desc = {};
    root_desc.NumParameters = 1;
    root_desc.pParameters = &parameter;
    ID3DBlob* blob = nullptr;
    CHECK(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, nullptr));
    ID3D12RootSignature* root = nullptr;
    CHECK(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                      IID_PPV_ARGS(&root)));
    blob->Release();

    // Two states: one draws; the other, for the queries, writes neither colors nor depth.
    D3D12_GRAPHICS_PIPELINE_STATE_DESC graphics = {};
    graphics.pRootSignature = root;
    graphics.VS = {kOcclusionVS, kOcclusionVSSize};
    graphics.PS = {kOcclusionPS, kOcclusionPSSize};
    graphics.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    graphics.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    graphics.RasterizerState.DepthClipEnable = TRUE;
    graphics.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    graphics.DepthStencilState.DepthEnable = TRUE;
    graphics.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
    graphics.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
    graphics.DSVFormat = DXGI_FORMAT_D32_FLOAT;
    graphics.SampleMask = UINT_MAX;
    graphics.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    graphics.NumRenderTargets = 1;
    graphics.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
    graphics.SampleDesc.Count = 1;
    ID3D12PipelineState* draw = nullptr;
    CHECK(device->CreateGraphicsPipelineState(&graphics, IID_PPV_ARGS(&draw)));
    graphics.BlendState.RenderTarget[0].RenderTargetWriteMask = 0;
    graphics.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
    ID3D12PipelineState* count = nullptr;
    CHECK(device->CreateGraphicsPipelineState(&graphics, IID_PPV_ARGS(&count)));

    D3D12_HEAP_PROPERTIES default_heap = {};
    default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_HEAP_PROPERTIES upload_heap = {};
    upload_heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_HEAP_PROPERTIES readback_heap = {};
    readback_heap.Type = D3D12_HEAP_TYPE_READBACK;
    auto buffer = [&](const D3D12_HEAP_PROPERTIES& heap, UINT64 size, D3D12_RESOURCE_STATES state,
                      ID3D12Resource** out) {
        const D3D12_RESOURCE_DESC d = buffer_desc(size);
        return device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, state, nullptr,
                                               IID_PPV_ARGS(out));
    };

    // The values predication looks at: eight bytes each.
    const uint64_t predicates[4] = {0, 0, 7, 0};
    ID3D12Resource* predicate_buffer = nullptr;
    CHECK(buffer(upload_heap, sizeof predicates, D3D12_RESOURCE_STATE_GENERIC_READ,
                 &predicate_buffer));
    void* mapped = nullptr;
    CHECK(predicate_buffer->Map(0, nullptr, &mapped));
    std::memcpy(mapped, predicates, sizeof predicates);
    predicate_buffer->Unmap(0, nullptr);
    // Query results, then the picture, in one readback buffer.
    ID3D12Resource* results = nullptr;
    CHECK(buffer(default_heap, 64, D3D12_RESOURCE_STATE_COPY_DEST, &results));
    const UINT64 picture_at = 512; // placed footprints sit on 512-byte boundaries
    ID3D12Resource* readback = nullptr;
    CHECK(buffer(readback_heap, picture_at + UINT64{kPitch} * kSize, D3D12_RESOURCE_STATE_COPY_DEST,
                 &readback));

    D3D12_QUERY_HEAP_DESC query_desc = {};
    query_desc.Type = D3D12_QUERY_HEAP_TYPE_OCCLUSION;
    query_desc.Count = 3;
    ID3D12QueryHeap* queries = nullptr;
    CHECK(device->CreateQueryHeap(&query_desc, IID_PPV_ARGS(&queries)));

    D3D12_RESOURCE_DESC target_desc = {};
    target_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    target_desc.Width = kSize;
    target_desc.Height = kSize;
    target_desc.DepthOrArraySize = 1;
    target_desc.MipLevels = 1;
    target_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    target_desc.SampleDesc.Count = 1;
    target_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    ID3D12Resource* target = nullptr;
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &target_desc,
                                          D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr,
                                          IID_PPV_ARGS(&target)));
    D3D12_RESOURCE_DESC depth_desc = target_desc;
    depth_desc.Format = DXGI_FORMAT_D32_FLOAT;
    depth_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    D3D12_CLEAR_VALUE depth_clear = {};
    depth_clear.Format = DXGI_FORMAT_D32_FLOAT;
    depth_clear.DepthStencil.Depth = 1.0f;
    ID3D12Resource* depth = nullptr;
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &depth_desc,
                                          D3D12_RESOURCE_STATE_DEPTH_WRITE, &depth_clear,
                                          IID_PPV_ARGS(&depth)));
    D3D12_DESCRIPTOR_HEAP_DESC heap_desc = {};
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    heap_desc.NumDescriptors = 1;
    ID3D12DescriptorHeap* rtv_heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&rtv_heap)));
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
    ID3D12DescriptorHeap* dsv_heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&dsv_heap)));
    const D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtv_heap->GetCPUDescriptorHandleForHeapStart();
    const D3D12_CPU_DESCRIPTOR_HANDLE dsv = dsv_heap->GetCPUDescriptorHandleForHeapStart();
    device->CreateRenderTargetView(target, nullptr, rtv);
    device->CreateDepthStencilView(depth, nullptr, dsv);

    ID3D12GraphicsCommandList* list = nullptr;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, draw,
                                    IID_PPV_ARGS(&list)));
    const float black[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    list->SetGraphicsRootSignature(root);
    const D3D12_VIEWPORT viewport = {0, 0, kSize, kSize, 0, 1};
    const D3D12_RECT scissor = {0, 0, kSize, kSize};
    list->RSSetViewports(1, &viewport);
    list->RSSetScissorRects(1, &scissor);
    list->OMSetRenderTargets(1, &rtv, FALSE, &dsv);
    list->ClearRenderTargetView(rtv, black, 0, nullptr);
    list->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    auto rectangle = [&](const Quad& r) {
        list->SetGraphicsRoot32BitConstants(0, 8, &r, 0);
        list->DrawInstanced(4, 1, 0, 0);
    };

    // The wall: the left half, in front.
    rectangle({-1, -1, 0, 1, 0.2f, 0, 0, 1});
    // What is behind it is counted, not drawn.
    list->SetPipelineState(count);
    list->BeginQuery(queries, D3D12_QUERY_TYPE_OCCLUSION, 0);
    rectangle({-1, -1, 1, 1, 0.5f, 1, 1, 1});
    list->EndQuery(queries, D3D12_QUERY_TYPE_OCCLUSION, 0);
    list->BeginQuery(queries, D3D12_QUERY_TYPE_BINARY_OCCLUSION, 1);
    rectangle({-0.9f, -0.5f, -0.1f, 0.5f, 0.5f, 1, 1, 1});
    list->EndQuery(queries, D3D12_QUERY_TYPE_BINARY_OCCLUSION, 1);
    list->BeginQuery(queries, D3D12_QUERY_TYPE_BINARY_OCCLUSION, 2);
    rectangle({0.1f, -0.5f, 0.9f, 0.5f, 0.5f, 1, 1, 1});
    list->EndQuery(queries, D3D12_QUERY_TYPE_BINARY_OCCLUSION, 2);

    // Predication: two bands run and two do not, then one that always does.
    list->SetPipelineState(draw);
    list->SetPredication(predicate_buffer, 0, D3D12_PREDICATION_OP_EQUAL_ZERO); // 0: on, skipped
    rectangle({0.1f, 0.6f, 0.9f, 0.9f, 0.3f, 1, 0, 0});
    list->SetPredication(predicate_buffer, 16, D3D12_PREDICATION_OP_EQUAL_ZERO); // 7: off, runs
    rectangle({0.1f, 0.2f, 0.9f, 0.5f, 0.3f, 0, 1, 0});
    list->SetPredication(predicate_buffer, 0, D3D12_PREDICATION_OP_NOT_EQUAL_ZERO); // 0: off, runs
    rectangle({0.1f, -0.2f, 0.9f, 0.1f, 0.3f, 1, 1, 0});
    list->SetPredication(predicate_buffer, 16, D3D12_PREDICATION_OP_NOT_EQUAL_ZERO); // 7: on
    rectangle({0.1f, -0.6f, 0.9f, -0.3f, 0.3f, 0, 1, 1});
    list->SetPredication(nullptr, 0, D3D12_PREDICATION_OP_EQUAL_ZERO);
    rectangle({0.1f, -0.9f, 0.9f, -0.7f, 0.3f, 1, 0, 1});

    list->ResolveQueryData(queries, D3D12_QUERY_TYPE_OCCLUSION, 0, 1, results, 0);
    list->ResolveQueryData(queries, D3D12_QUERY_TYPE_BINARY_OCCLUSION, 1, 2, results, 8);
    D3D12_RESOURCE_BARRIER barrier = {};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = target;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
    list->ResourceBarrier(1, &barrier);
    D3D12_RESOURCE_BARRIER results_barrier = barrier;
    results_barrier.Transition.pResource = results;
    results_barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    list->ResourceBarrier(1, &results_barrier);
    list->CopyBufferRegion(readback, 0, results, 0, 24);
    D3D12_TEXTURE_COPY_LOCATION destination = {};
    destination.pResource = readback;
    destination.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    destination.PlacedFootprint.Offset = picture_at;
    destination.PlacedFootprint.Footprint = {DXGI_FORMAT_R8G8B8A8_UNORM, kSize, kSize, 1, kPitch};
    D3D12_TEXTURE_COPY_LOCATION source = {};
    source.pResource = target;
    source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    list->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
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
    uint64_t counts[3];
    std::memcpy(counts, bytes, sizeof counts);
    // The full-screen rectangle has half its samples behind the wall; the second is all behind it
    // and the third all beside it. A binary query gives 0 or 1.
    UINT wrong = 0;
    wrong += counts[0] == 2048 ? 0 : 1;
    wrong += counts[1] == 0 ? 0 : 1;
    wrong += counts[2] == 1 ? 0 : 1;
    // The bands, by the center of each: the wall, then red (skipped), green, yellow, cyan
    // (skipped), magenta; black where nothing was drawn.
    struct Probe {
        UINT x, y;
        unsigned char r, g, b;
    };
    // y counts down from the top; clip y of 0.75 is row 8.
    const Probe probes[] = {{8, 32, 0, 0, 255},    {48, 8, 0, 0, 0},  {48, 20, 0, 255, 0},
                            {48, 36, 255, 255, 0}, {48, 50, 0, 0, 0}, {48, 58, 255, 0, 255},
                            {20, 60, 0, 0, 255}};
    for (const Probe& probe : probes) {
        const unsigned char* p =
            bytes + picture_at + size_t{probe.y} * kPitch + size_t{probe.x} * 4;
        const bool right = p[0] == probe.r && p[1] == probe.g && p[2] == probe.b;
        wrong += right ? 0 : 1;
        std::printf("  (%u,%u): %u,%u,%u%s\n", probe.x, probe.y, p[0], p[1], p[2],
                    right ? "" : "  WRONG");
    }
    std::printf("occlusion: counts %llu %llu %llu, %u wrong\n",
                static_cast<unsigned long long>(counts[0]),
                static_cast<unsigned long long>(counts[1]),
                static_cast<unsigned long long>(counts[2]), wrong);
    readback->Unmap(0, nullptr);

    ME_CloseHandle(fence_event);
    fence->Release();
    list->Release();
    dsv_heap->Release();
    rtv_heap->Release();
    depth->Release();
    target->Release();
    queries->Release();
    readback->Release();
    results->Release();
    predicate_buffer->Release();
    count->Release();
    draw->Release();
    root->Release();
    allocator->Release();
    queue->Release();
    device->Release();
    return wrong == 0 ? 0 : 1;
}
