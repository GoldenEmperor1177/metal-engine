// Stream output: a vertex shader's outputs are written to two buffers by three draws, and the
// program reads back what they hold and how full each says it is. The first draw is six vertices,
// the second names three of them by index and is appended to the first, and the third does not fit
// in the buffers, so nothing of it is written and the sizes stay as they were.
#include <d3d12.h>
#include <dxgi1_4.h>
#include <metal_engine.h>

#include <cmath>
#include <cstdio>
#include <cstring>

#ifdef ME_DXBC
#include "streamout_dxbc_shaders.h"
#else
#include "streamout_shaders.h"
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

struct Vertex {
    float position[3];
    float color[4];
};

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
    // The two flags together: the header's operators for a flag set are what the analyzer doubts.
    const UINT root_flags = 0x1 | 0x40; // input assembler input layout, stream output
    std::memcpy(&root_desc.Flags, &root_flags, sizeof(root_flags));
    ID3DBlob* blob = nullptr;
    CHECK(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, nullptr));
    ID3D12RootSignature* root = nullptr;
    CHECK(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                      IID_PPV_ARGS(&root)));
    blob->Release();

    // Slot 0 gets the position and the color, 32 bytes a vertex; slot 1 the texture coordinates.
    const D3D12_SO_DECLARATION_ENTRY declaration[3] = {
        {0, "SV_Position", 0, 0, 4, 0}, {0, "COLOR", 0, 0, 4, 0}, {0, "TEXCOORD", 0, 0, 2, 1}};
    // The shader makes the position first, so the outputs sit in a different order from the
    // declaration of slot 0 only by the position being a system value.
    const UINT strides[2] = {32, 8};
    D3D12_INPUT_ELEMENT_DESC layout[2] = {{"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,
                                           D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
                                          {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 12,
                                           D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0}};
    D3D12_GRAPHICS_PIPELINE_STATE_DESC pso_desc = {};
    pso_desc.pRootSignature = root;
    pso_desc.VS = {kStreamOutVS, kStreamOutVSSize};
    pso_desc.StreamOutput.pSODeclaration = declaration;
    pso_desc.StreamOutput.NumEntries = 3;
    pso_desc.StreamOutput.pBufferStrides = strides;
    pso_desc.StreamOutput.NumStrides = 2;
    pso_desc.StreamOutput.RasterizedStream = D3D12_SO_NO_RASTERIZED_STREAM;
    pso_desc.InputLayout = {layout, 2};
    pso_desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    pso_desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    pso_desc.SampleMask = UINT_MAX;
    pso_desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pso_desc.SampleDesc.Count = 1;
    ID3D12PipelineState* pipeline = nullptr;
    CHECK(device->CreateGraphicsPipelineState(&pso_desc, IID_PPV_ARGS(&pipeline)));

    D3D12_HEAP_PROPERTIES default_heap = {};
    default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_HEAP_PROPERTIES upload_heap = {};
    upload_heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_HEAP_PROPERTIES readback_heap = {};
    readback_heap.Type = D3D12_HEAP_TYPE_READBACK;

    // Six vertices and three indices for the second draw.
    Vertex vertices[6];
    for (int i = 0; i < 6; ++i) {
        vertices[i] = {{(float)i, (float)i + 0.5f, 0.25f}, {0.1f * i, 0.2f, 0.3f, 1.0f}};
    }
    const unsigned short indices[3] = {5, 4, 3};
    const D3D12_RESOURCE_DESC input_desc = buffer_desc(512);
    ID3D12Resource* input = nullptr;
    CHECK(device->CreateCommittedResource(&upload_heap, D3D12_HEAP_FLAG_NONE, &input_desc,
                                          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                          IID_PPV_ARGS(&input)));
    void* mapped = nullptr;
    CHECK(input->Map(0, nullptr, &mapped));
    std::memcpy(mapped, vertices, sizeof(vertices));
    std::memcpy(static_cast<char*>(mapped) + 256, indices, sizeof(indices));
    input->Unmap(0, nullptr);

    // The two stream output buffers (320 and 80 bytes: room for nine vertices of the first and
    // nine of the second, less one primitive) and the two 64-bit sizes of what they hold.
    ID3D12Resource* targets[2] = {};
    const UINT64 target_bytes[2] = {320, 80};
    for (int i = 0; i < 2; ++i) {
        const D3D12_RESOURCE_DESC desc = buffer_desc(target_bytes[i]);
        CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &desc,
                                              D3D12_RESOURCE_STATE_COMMON, nullptr,
                                              IID_PPV_ARGS(&targets[i])));
    }
    ID3D12Resource* counters = nullptr;
    const D3D12_RESOURCE_DESC counters_desc = buffer_desc(16);
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &counters_desc,
                                          D3D12_RESOURCE_STATE_COMMON, nullptr,
                                          IID_PPV_ARGS(&counters)));
    ID3D12Resource* zero = nullptr;
    CHECK(device->CreateCommittedResource(&upload_heap, D3D12_HEAP_FLAG_NONE, &counters_desc,
                                          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                          IID_PPV_ARGS(&zero)));
    CHECK(zero->Map(0, nullptr, &mapped));
    std::memset(mapped, 0, 16);
    zero->Unmap(0, nullptr);
    const UINT readback_bytes = 2 * (320 + 80 + 16);
    const D3D12_RESOURCE_DESC readback_desc = buffer_desc(readback_bytes);
    ID3D12Resource* readback = nullptr;
    CHECK(device->CreateCommittedResource(&readback_heap, D3D12_HEAP_FLAG_NONE, &readback_desc,
                                          D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                          IID_PPV_ARGS(&readback)));

    // Two stream output statistics queries: one around the three draws of the first list, one
    // around the geometry shader's draw in the second.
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
    // The sizes start at zero, which a copy from the zero buffer says.
    transition(counters, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    list->CopyBufferRegion(counters, 0, zero, 0, 16);
    transition(counters, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_STREAM_OUT);
    for (ID3D12Resource* target : targets) {
        transition(target, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_STREAM_OUT);
    }

    D3D12_STREAM_OUTPUT_BUFFER_VIEW views[2] = {};
    for (int i = 0; i < 2; ++i) {
        views[i].BufferLocation = targets[i]->GetGPUVirtualAddress();
        views[i].SizeInBytes = target_bytes[i];
        views[i].BufferFilledSizeLocation = counters->GetGPUVirtualAddress() + size_t{8} * i;
    }
    list->SetGraphicsRootSignature(root);
    list->SOSetTargets(0, 2, views);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    D3D12_VERTEX_BUFFER_VIEW vertex_view = {input->GetGPUVirtualAddress(), sizeof(vertices),
                                            sizeof(Vertex)};
    list->IASetVertexBuffers(0, 1, &vertex_view);
    D3D12_INDEX_BUFFER_VIEW index_view = {input->GetGPUVirtualAddress() + 256, sizeof(indices),
                                          DXGI_FORMAT_R16_UINT};
    list->BeginQuery(queries, D3D12_QUERY_TYPE_SO_STATISTICS_STREAM0, 0);
    list->DrawInstanced(6, 1, 0, 0); // 6 vertices, in two triangles
    list->IASetIndexBuffer(&index_view);
    list->DrawIndexedInstanced(3, 1, 0, 0, 0); // three more, appended
    list->DrawInstanced(3, 1, 0, 0);           // no room: nothing of it is written
    list->EndQuery(queries, D3D12_QUERY_TYPE_SO_STATISTICS_STREAM0, 0);
    for (ID3D12Resource* target : targets) {
        transition(target, D3D12_RESOURCE_STATE_STREAM_OUT, D3D12_RESOURCE_STATE_COPY_SOURCE);
    }
    transition(counters, D3D12_RESOURCE_STATE_STREAM_OUT, D3D12_RESOURCE_STATE_COPY_SOURCE);
    list->CopyBufferRegion(readback, 0, targets[0], 0, 320);
    list->CopyBufferRegion(readback, 320, targets[1], 0, 80);
    list->CopyBufferRegion(readback, 400, counters, 0, 16);
    // A triangle strip of five vertices, written to the same buffers from the start: three
    // triangles, the odd one with its first two vertices swapped.
    transition(targets[0], D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
    transition(targets[1], D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
    transition(counters, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
    list->CopyBufferRegion(counters, 0, zero, 0, 16);
    transition(counters, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_STREAM_OUT);
    for (ID3D12Resource* target : targets) {
        transition(target, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_STREAM_OUT);
    }
    list->SOSetTargets(0, 2, views);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    list->DrawInstanced(5, 1, 0, 0);
    for (ID3D12Resource* target : targets) {
        transition(target, D3D12_RESOURCE_STATE_STREAM_OUT, D3D12_RESOURCE_STATE_COPY_SOURCE);
    }
    transition(counters, D3D12_RESOURCE_STATE_STREAM_OUT, D3D12_RESOURCE_STATE_COPY_SOURCE);
    list->CopyBufferRegion(readback, 416, targets[0], 0, 320);
    list->CopyBufferRegion(readback, 416 + 320, targets[1], 0, 80);
    list->CopyBufferRegion(readback, 416 + 400, counters, 0, 16);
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
            std::printf("streamout: %s (%u)\n", what, a);
            ++wrong;
        }
    };
    // What the nine vertices that fit hold: the six of the first draw, then 5, 4 and 3.
    const int order[9] = {0, 1, 2, 3, 4, 5, 5, 4, 3};
    for (int v = 0; v < 9; ++v) {
        const int i = order[v];
        float first[8];
        float second[2];
        std::memcpy(first, bytes + size_t{32} * v, sizeof(first));
        std::memcpy(second, bytes + 320 + size_t{8} * v, sizeof(second));
        const float expected_first[8] = {(float)i, (float)i + 0.5f, 0.25f, 1.0f, 0.05f * i,
                                         0.1f,     0.15f,           0.5f};
        for (int c = 0; c < 8; ++c) {
            if (std::fabs(first[c] - expected_first[c]) >= 1e-5f && wrong < 12) {
                std::printf("streamout: vertex %d component %d is %g, expected %g\n", v, c,
                            first[c], expected_first[c]);
            }
            check(std::fabs(first[c] - expected_first[c]) < 1e-5f, "slot 0 value", v * 8 + c);
        }
        // The vertex id is the position in the draw: 0 to 5, then the index values 5, 4, 3 name
        // the vertices but the id of an indexed draw is the index value.
        check(std::fabs(second[0] - (float)i) < 1e-5f && std::fabs(second[1] - 10.0f * i) < 1e-4f,
              "slot 1 value", v);
    }
    // The last 32 bytes of the first buffer and 8 of the second were never written.
    for (int b = 288; b < 320; ++b) {
        check(bytes[b] == 0, "slot 0 past the end", b);
    }
    for (int b = 72; b < 80; ++b) {
        check(bytes[320 + b] == 0, "slot 1 past the end", b);
    }
    unsigned long long filled[2];
    std::memcpy(filled, bytes + 400, sizeof(filled));
    check(filled[0] == 288, "first filled size", (unsigned)filled[0]);
    check(filled[1] == 72, "second filled size", (unsigned)filled[1]);
    // The strip: the triangles (0 1 2), (1 3 2) and (2 3 4) in that order, the second with its
    // last two vertices swapped so that it keeps the winding. Direct3D 12 writes them so.
    const int strip_order[9] = {0, 1, 2, 1, 3, 2, 2, 3, 4};
    for (int v = 0; v < 9; ++v) {
        float first[8];
        std::memcpy(first, bytes + 416 + size_t{32} * v, sizeof(first));
        if (std::fabs(first[0] - (float)strip_order[v]) >= 1e-5f) {
            std::printf("streamout: strip vertex %d is %g, expected %d\n", v, first[0],
                        strip_order[v]);
        }
        check(std::fabs(first[0] - (float)strip_order[v]) < 1e-5f, "strip order", v);
    }
    unsigned long long strip_filled[2];
    std::memcpy(strip_filled, bytes + 416 + 400, sizeof(strip_filled));
    check(strip_filled[0] == 288 && strip_filled[1] == 72, "strip filled sizes",
          (unsigned)strip_filled[0]);
    readback->Unmap(0, nullptr);

    // The same buffers again from the start, for two more pipelines: a geometry shader that makes
    // a square of two triangles from every point, streamed out; and the vertex shader that also
    // draws what it streams out, to a render target.
    D3D12_GRAPHICS_PIPELINE_STATE_DESC gs_desc = pso_desc;
    gs_desc.VS = {kStreamOutVS, kStreamOutVSSize};
    gs_desc.GS = {kStreamOutGS, kStreamOutGSSize};
    gs_desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT;
    ID3D12PipelineState* gs_pipeline = nullptr;
    CHECK(device->CreateGraphicsPipelineState(&gs_desc, IID_PPV_ARGS(&gs_pipeline)));
    D3D12_GRAPHICS_PIPELINE_STATE_DESC draw_desc = pso_desc;
    draw_desc.PS = {kStreamOutPS, kStreamOutPSSize};
    draw_desc.StreamOutput.RasterizedStream = 0;
    draw_desc.NumRenderTargets = 1;
    draw_desc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    draw_desc.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
    ID3D12PipelineState* draw_pipeline = nullptr;
    CHECK(device->CreateGraphicsPipelineState(&draw_desc, IID_PPV_ARGS(&draw_pipeline)));

    // A render target 64 pixels wide, so that a row is 256 bytes, and a triangle that covers it.
    D3D12_RESOURCE_DESC target_desc = buffer_desc(0);
    target_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    target_desc.Width = 64;
    target_desc.Height = 4;
    target_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    target_desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    target_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    ID3D12Resource* picture = nullptr;
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &target_desc,
                                          D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr,
                                          IID_PPV_ARGS(&picture)));
    D3D12_DESCRIPTOR_HEAP_DESC rtv_heap_desc = {};
    rtv_heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    rtv_heap_desc.NumDescriptors = 1;
    ID3D12DescriptorHeap* rtv_heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&rtv_heap_desc, IID_PPV_ARGS(&rtv_heap)));
    device->CreateRenderTargetView(picture, nullptr,
                                   rtv_heap->GetCPUDescriptorHandleForHeapStart());
    const Vertex covering[3] = {{{-1, -1, 0}, {1.0f, 0.5f, 0.25f, 1.0f}},
                                {{3, -1, 0}, {1.0f, 0.5f, 0.25f, 1.0f}},
                                {{-1, 3, 0}, {1.0f, 0.5f, 0.25f, 1.0f}}};
    CHECK(input->Map(0, nullptr, &mapped));
    std::memcpy(static_cast<char*>(mapped) + 384, covering, sizeof(covering));
    input->Unmap(0, nullptr);
    ID3D12Resource* readback2 = nullptr;
    const D3D12_RESOURCE_DESC readback2_desc = buffer_desc(2048);
    CHECK(device->CreateCommittedResource(&readback_heap, D3D12_HEAP_FLAG_NONE, &readback2_desc,
                                          D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                          IID_PPV_ARGS(&readback2)));

    // Points for the geometry shader's pipeline: the first three vertices of the input.
    CHECK(allocator->Reset());
    ID3D12GraphicsCommandList* second = nullptr;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, gs_pipeline,
                                    IID_PPV_ARGS(&second)));
    auto move = [&](ID3D12Resource* resource, D3D12_RESOURCE_STATES before,
                    D3D12_RESOURCE_STATES after) {
        D3D12_RESOURCE_BARRIER barrier = {};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition.pResource = resource;
        barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        barrier.Transition.StateBefore = before;
        barrier.Transition.StateAfter = after;
        second->ResourceBarrier(1, &barrier);
    };
    auto reset_counters = [&]() {
        move(counters, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
        second->CopyBufferRegion(counters, 0, zero, 0, 16);
        move(counters, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_STREAM_OUT);
        for (ID3D12Resource* target : targets) {
            move(target, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_STREAM_OUT);
        }
    };
    auto finish_counters = [&]() {
        for (ID3D12Resource* target : targets) {
            move(target, D3D12_RESOURCE_STATE_STREAM_OUT, D3D12_RESOURCE_STATE_COPY_SOURCE);
        }
        move(counters, D3D12_RESOURCE_STATE_STREAM_OUT, D3D12_RESOURCE_STATE_COPY_SOURCE);
    };
    // The buffers were left in the state of a copy source by the first list.
    reset_counters();
    // Three points make three squares, eighteen vertices; the buffers hold nine of the first slot's
    // 32 bytes at most (320), so the geometry shader's output fills them and stops.
    second->SetGraphicsRootSignature(root);
    second->SOSetTargets(0, 2, views);
    second->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_POINTLIST);
    second->IASetVertexBuffers(0, 1, &vertex_view);
    second->BeginQuery(queries, D3D12_QUERY_TYPE_SO_STATISTICS_STREAM0, 1);
    second->DrawInstanced(3, 1, 0, 0);
    second->EndQuery(queries, D3D12_QUERY_TYPE_SO_STATISTICS_STREAM0, 1);
    finish_counters();
    second->CopyBufferRegion(readback2, 0, targets[0], 0, 320);
    second->CopyBufferRegion(readback2, 320, targets[1], 0, 80);
    second->CopyBufferRegion(readback2, 400, counters, 0, 16);
    // The drawing pipeline: the covering triangle, streamed out and drawn.
    reset_counters();
    second->SetPipelineState(draw_pipeline);
    const D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtv_heap->GetCPUDescriptorHandleForHeapStart();
    second->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    const D3D12_VIEWPORT viewport = {0, 0, 64, 4, 0, 1};
    const D3D12_RECT scissor = {0, 0, 64, 4};
    second->RSSetViewports(1, &viewport);
    second->RSSetScissorRects(1, &scissor);
    const float clear[4] = {0, 0, 0, 0};
    second->ClearRenderTargetView(rtv, clear, 0, nullptr);
    second->SOSetTargets(0, 2, views);
    second->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    D3D12_VERTEX_BUFFER_VIEW covering_view = {input->GetGPUVirtualAddress() + 384, sizeof(covering),
                                              sizeof(Vertex)};
    second->IASetVertexBuffers(0, 1, &covering_view);
    second->DrawInstanced(3, 1, 0, 0);
    finish_counters();
    move(picture, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
    D3D12_TEXTURE_COPY_LOCATION destination = {};
    destination.pResource = readback2;
    destination.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    destination.PlacedFootprint.Offset = 512; // a multiple of 512, as a footprint needs
    destination.PlacedFootprint.Footprint = {DXGI_FORMAT_R8G8B8A8_UNORM, 64, 4, 1, 256};
    D3D12_TEXTURE_COPY_LOCATION source = {};
    source.pResource = picture;
    source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    second->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
    second->CopyBufferRegion(readback2, 1536, targets[0], 0, 96);
    second->ResolveQueryData(queries, D3D12_QUERY_TYPE_SO_STATISTICS_STREAM0, 0, 2, query_results,
                             0);
    move(query_results, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
    second->CopyBufferRegion(readback2, 1664, query_results, 0, 32);
    CHECK(second->Close());
    ID3D12CommandList* second_lists[] = {second};
    queue->ExecuteCommandLists(1, second_lists);
    CHECK(queue->Signal(fence, 2));
    if (fence->GetCompletedValue() < 2) {
        CHECK(fence->SetEventOnCompletion(2, fence_event));
        ME_WaitForSingleObject(fence_event, ME_INFINITE);
    }
    CHECK(
        readback2->Map(0, nullptr, reinterpret_cast<void**>(const_cast<unsigned char**>(&bytes))));
    // Each point makes the triangles (0 1 2) and (1 3 2) of a square of four corners.
    const int corners[6] = {0, 1, 2, 1, 3, 2};
    unsigned long long gs_filled[2];
    std::memcpy(gs_filled, bytes + 400, sizeof(gs_filled));
    // Nine vertices fit in the first buffer (320 bytes, 32 each), and in the second (80 bytes, 8
    // each): the first nine, three whole triangles.
    check(gs_filled[0] == 288 && gs_filled[1] == 72, "geometry filled sizes",
          (unsigned)gs_filled[0]);
    for (int v = 0; v < 9; ++v) {
        float first[8];
        float tex[2];
        std::memcpy(first, bytes + size_t{32} * v, sizeof(first));
        std::memcpy(tex, bytes + 320 + size_t{8} * v, sizeof(tex));
        const int point = v / 6;
        const int corner = corners[v % 6];
        const float x = (float)point + (float)(corner & 1) * 0.25f;
        const float y = (float)point + 0.5f + (float)(corner >> 1) * 0.25f;
        const bool ok = std::fabs(first[0] - x) < 1e-5f && std::fabs(first[1] - y) < 1e-5f &&
                        std::fabs(tex[0] - (float)point) < 1e-5f &&
                        std::fabs(tex[1] - (10.0f * point + (float)corner)) < 1e-4f;
        if (!ok) {
            std::printf(
                "streamout: geometry vertex %d is %g %g tex %g %g, expected %g %g tex %d %g\n", v,
                first[0], first[1], tex[0], tex[1], x, y, point, 10.0f * point + (float)corner);
        }
        check(ok, "geometry vertex", v);
    }
    // The drawn triangle: a pixel is the color the shader gave it, and the buffer holds the
    // three vertices.
    const unsigned char* pixel = bytes + size_t{512 + 256 * 2 + 4 * 10};
    check(pixel[0] == 128 && pixel[1] == 64 && pixel[2] == 32 && pixel[3] == 128, "drawn pixel",
          pixel[0]);
    float drawn[8];
    std::memcpy(drawn, bytes + 1536, sizeof(drawn));
    check(std::fabs(drawn[0] + 1.0f) < 1e-5f && std::fabs(drawn[1] + 1.0f) < 1e-5f &&
              std::fabs(drawn[4] - 0.5f) < 1e-5f,
          "streamed while drawing", 0);
    // The queries: the first list's three draws wrote three primitives of the four they made (the
    // last did not fit); the geometry shader's wrote three of the six it made, as the buffers
    // filled.
    unsigned long long counts[4];
    std::memcpy(counts, bytes + 1664, sizeof(counts));
    check(counts[0] == 3 && counts[1] == 4, "first query", (unsigned)counts[0]);
    check(counts[2] == 3 && counts[3] == 6, "geometry query", (unsigned)counts[2]);
    readback2->Unmap(0, nullptr);
    std::printf("streamout: %u values wrong, %llu and %llu bytes written\n", wrong, filled[0],
                filled[1]);
    return wrong == 0 ? 0 : 1;
}
