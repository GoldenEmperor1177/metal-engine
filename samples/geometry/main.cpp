// Draws points as quads through a geometry shader and writes the presented frame to a PNG.
#include <d3d12.h>
#include <dxgi1_4.h>
#include <metal_engine.h>

#include <cstdint>
#include <cstdio>
#include <cstring>

#ifdef ME_DXBC
#include "geometry_dxbc_shaders.h"
#else
#include "geometry_shaders.h"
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

struct Vertex {
    float position[2];
    float color[4];
};

void print_diagnostic(const char* message) {
    std::fprintf(stderr, "metal-engine: %s\n", message);
}

} // namespace

int main(int argc, char** argv) {
    const char* out_path = argc > 1 ? argv[1] : "geometry.png";
    const UINT width = 640;
    const UINT height = 360;
    const UINT frame_count = 2;

    ME_SetLogCallback(print_diagnostic);
    HWND window = ME_CreateOffscreenWindow(width, height);

    IDXGIFactory4* factory = nullptr;
    CHECK(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)));
    IDXGIAdapter1* adapter = nullptr;
    CHECK(factory->EnumAdapters1(0, &adapter));
    ID3D12Device* device = nullptr;
    CHECK(D3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)));

    D3D12_COMMAND_QUEUE_DESC queue_desc = {};
    queue_desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    ID3D12CommandQueue* queue = nullptr;
    CHECK(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)));

    DXGI_SWAP_CHAIN_DESC1 chain_desc = {};
    chain_desc.Width = width;
    chain_desc.Height = height;
    chain_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    chain_desc.SampleDesc.Count = 1;
    chain_desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    chain_desc.BufferCount = frame_count;
    chain_desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    IDXGISwapChain1* chain1 = nullptr;
    CHECK(factory->CreateSwapChainForHwnd(queue, window, &chain_desc, nullptr, nullptr, &chain1));
    IDXGISwapChain3* chain = nullptr;
    CHECK(chain1->QueryInterface(IID_PPV_ARGS(&chain)));

    D3D12_DESCRIPTOR_HEAP_DESC heap_desc = {};
    heap_desc.NumDescriptors = frame_count;
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    ID3D12DescriptorHeap* rtv_heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&rtv_heap)));
    const UINT rtv_step = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

    ID3D12Resource* targets[frame_count] = {};
    D3D12_CPU_DESCRIPTOR_HANDLE handle = rtv_heap->GetCPUDescriptorHandleForHeapStart();
    for (UINT i = 0; i < frame_count; ++i) {
        CHECK(chain->GetBuffer(i, IID_PPV_ARGS(&targets[i])));
        device->CreateRenderTargetView(targets[i], nullptr, handle);
        handle.ptr += rtv_step;
    }

    ID3D12CommandAllocator* allocator = nullptr;
    CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)));

    D3D12_ROOT_PARAMETER parameter = {};
    parameter.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameter.Constants.Num32BitValues = 4;
    parameter.ShaderVisibility = D3D12_SHADER_VISIBILITY_GEOMETRY;
    D3D12_ROOT_SIGNATURE_DESC root_desc = {};
    root_desc.NumParameters = 1;
    root_desc.pParameters = &parameter;
    root_desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
    ID3DBlob* signature = nullptr;
    ID3DBlob* errors = nullptr;
    CHECK(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &signature,
                                      &errors));
    ID3D12RootSignature* root_signature = nullptr;
    CHECK(device->CreateRootSignature(0, signature->GetBufferPointer(), signature->GetBufferSize(),
                                      IID_PPV_ARGS(&root_signature)));

    const D3D12_INPUT_ELEMENT_DESC layout[] = {{"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0,
                                                D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
                                               {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 8,
                                                D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0}};
    D3D12_GRAPHICS_PIPELINE_STATE_DESC pso_desc = {};
    pso_desc.InputLayout = {layout, 2};
    pso_desc.pRootSignature = root_signature;
    pso_desc.VS = {kGeometryVS, kGeometryVSSize};
    pso_desc.GS = {kGeometryGS, kGeometryGSSize};
    pso_desc.PS = {kGeometryPS, kGeometryPSSize};
    pso_desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    pso_desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    pso_desc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    pso_desc.SampleMask = UINT_MAX;
    pso_desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT;
    pso_desc.NumRenderTargets = 1;
    pso_desc.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
    pso_desc.SampleDesc.Count = 1;
    ID3D12PipelineState* pipeline = nullptr;
    CHECK(device->CreateGraphicsPipelineState(&pso_desc, IID_PPV_ARGS(&pipeline)));

    ID3D12GraphicsCommandList* list = nullptr;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, pipeline,
                                    IID_PPV_ARGS(&list)));
    CHECK(list->Close());

    // A grid of points; every fifth has no alpha, so the shader draws nothing for it.
    constexpr UINT kColumns = 4;
    constexpr UINT kRows = 3;
    constexpr UINT kPoints = kColumns * kRows;
    // Two vertices come before the grid and one index before its indices, so the draw has to
    // use a base vertex and a first index.
    constexpr UINT kSkipped = 2;
    Vertex vertices[kSkipped + kPoints] = {};
    for (UINT i = 0; i < kPoints; ++i) {
        const float x = -0.75f + 0.5f * static_cast<float>(i % kColumns);
        const UINT row = i / kColumns;
        const float y = 0.6f - 0.6f * static_cast<float>(row);
        const float t = static_cast<float>(i) / static_cast<float>(kPoints);
        vertices[kSkipped + i] = {
            {x, y}, {1.0f - t, 0.3f + 0.5f * t, 0.2f + t * 0.8f, i % 5 == 4 ? 0.0f : 1.0f}};
    }
    D3D12_HEAP_PROPERTIES upload_heap = {};
    upload_heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC buffer_desc = {};
    buffer_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer_desc.Width = sizeof(vertices);
    buffer_desc.Height = 1;
    buffer_desc.DepthOrArraySize = 1;
    buffer_desc.MipLevels = 1;
    buffer_desc.SampleDesc.Count = 1;
    buffer_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ID3D12Resource* vertex_buffer = nullptr;
    CHECK(device->CreateCommittedResource(&upload_heap, D3D12_HEAP_FLAG_NONE, &buffer_desc,
                                          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                          IID_PPV_ARGS(&vertex_buffer)));
    void* mapped = nullptr;
    CHECK(vertex_buffer->Map(0, nullptr, &mapped));
    std::memcpy(mapped, vertices, sizeof(vertices));
    vertex_buffer->Unmap(0, nullptr);

    uint16_t indices[1 + kPoints] = {0xffff};
    for (UINT i = 0; i < kPoints; ++i) {
        indices[1 + i] = static_cast<uint16_t>(i);
    }
    D3D12_RESOURCE_DESC index_desc = buffer_desc;
    index_desc.Width = sizeof(indices);
    ID3D12Resource* index_buffer = nullptr;
    CHECK(device->CreateCommittedResource(&upload_heap, D3D12_HEAP_FLAG_NONE, &index_desc,
                                          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                          IID_PPV_ARGS(&index_buffer)));
    CHECK(index_buffer->Map(0, nullptr, &mapped));
    std::memcpy(mapped, indices, sizeof(indices));
    index_buffer->Unmap(0, nullptr);
    D3D12_INDEX_BUFFER_VIEW index_view = {};
    index_view.BufferLocation = index_buffer->GetGPUVirtualAddress();
    index_view.SizeInBytes = sizeof(indices);
    index_view.Format = DXGI_FORMAT_R16_UINT;

    // Two values for predication: with the "not equal to zero" operation, a draw is skipped under
    // the first value and let through under the second.
    D3D12_RESOURCE_DESC predicate_desc = buffer_desc;
    predicate_desc.Width = 16;
    ID3D12Resource* predicate = nullptr;
    CHECK(device->CreateCommittedResource(&upload_heap, D3D12_HEAP_FLAG_NONE, &predicate_desc,
                                          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                          IID_PPV_ARGS(&predicate)));
    CHECK(predicate->Map(0, nullptr, &mapped));
    const unsigned long long predicate_values[2] = {1, 0};
    std::memcpy(mapped, predicate_values, sizeof(predicate_values));
    predicate->Unmap(0, nullptr);

    // The real draw runs through ExecuteIndirect, with arguments a copy on the GPU wrote.
    D3D12_RESOURCE_DESC args_desc = buffer_desc;
    args_desc.Width = 128;
    ID3D12Resource* args_source = nullptr;
    CHECK(device->CreateCommittedResource(&upload_heap, D3D12_HEAP_FLAG_NONE, &args_desc,
                                          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                          IID_PPV_ARGS(&args_source)));
    CHECK(args_source->Map(0, nullptr, &mapped));
    // Two commands, each setting the four root constants and then drawing: the decoy's size, then
    // the picture's.
    struct Command {
        float constants[4];
        UINT draw[5];
    };
    const Command commands[2] = {{{0.6f, 0.0f, 0.0f, 0.0f}, {kPoints, 1, 1, kSkipped, 0}},
                                 {{0.18f, 0.0f, 0.0f, 0.0f}, {kPoints, 1, 1, kSkipped, 0}}};
    std::memcpy(mapped, commands, sizeof(commands));
    args_source->Unmap(0, nullptr);
    D3D12_HEAP_PROPERTIES default_heap = {};
    default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    ID3D12Resource* args_buffer = nullptr;
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &args_desc,
                                          D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                          IID_PPV_ARGS(&args_buffer)));
    D3D12_INDIRECT_ARGUMENT_DESC arguments[2] = {};
    arguments[0].Type = D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT;
    arguments[0].Constant = {0, 0, 4};
    arguments[1].Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED;
    D3D12_COMMAND_SIGNATURE_DESC signature_desc = {};
    signature_desc.ByteStride = sizeof(Command);
    signature_desc.NumArgumentDescs = 2;
    signature_desc.pArgumentDescs = arguments;
    ID3D12CommandSignature* draw_signature = nullptr;
    CHECK(device->CreateCommandSignature(&signature_desc, root_signature,
                                         IID_PPV_ARGS(&draw_signature)));

    D3D12_VERTEX_BUFFER_VIEW vertex_view = {};
    vertex_view.BufferLocation = vertex_buffer->GetGPUVirtualAddress();
    vertex_view.StrideInBytes = sizeof(Vertex);
    vertex_view.SizeInBytes = sizeof(vertices);

    ID3D12Fence* fence = nullptr;
    CHECK(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
    HANDLE fence_event = ME_CreateEvent(FALSE, FALSE);
    UINT64 fence_value = 0;

    const D3D12_VIEWPORT viewport = {
        0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f};
    const D3D12_RECT scissor = {0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};

    for (UINT frame = 0; frame < 3; ++frame) {
        const UINT index = chain->GetCurrentBackBufferIndex();
        CHECK(allocator->Reset());
        CHECK(list->Reset(allocator, pipeline));

        list->SetGraphicsRootSignature(root_signature);
        if (frame == 0) {
            list->CopyBufferRegion(args_buffer, 0, args_source, 0, 128);
            D3D12_RESOURCE_BARRIER to_arguments = {};
            to_arguments.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            to_arguments.Transition.pResource = args_buffer;
            to_arguments.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
            to_arguments.Transition.StateAfter = D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT;
            to_arguments.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            list->ResourceBarrier(1, &to_arguments);
        }
        list->RSSetViewports(1, &viewport);
        list->RSSetScissorRects(1, &scissor);

        D3D12_RESOURCE_BARRIER to_target = {};
        to_target.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        to_target.Transition.pResource = targets[index];
        to_target.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
        to_target.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
        to_target.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        list->ResourceBarrier(1, &to_target);

        D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtv_heap->GetCPUDescriptorHandleForHeapStart();
        rtv.ptr += static_cast<SIZE_T>(index) * rtv_step;
        list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
        const float clear_color[4] = {0.0f, 0.2f, 0.4f, 1.0f};
        list->ClearRenderTargetView(rtv, clear_color, 0, nullptr);
        list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_POINTLIST);
        list->IASetVertexBuffers(0, 1, &vertex_view);
        list->IASetIndexBuffer(&index_view);
        // A bigger shape that the predicate skips: it would be seen if it were drawn.
        list->SetPredication(predicate, 0, D3D12_PREDICATION_OP_NOT_EQUAL_ZERO);
        list->ExecuteIndirect(draw_signature, 1, args_buffer, 0, nullptr, 0);
        // The picture itself, drawn under a predicate that lets it through.
        list->SetPredication(predicate, 8, D3D12_PREDICATION_OP_NOT_EQUAL_ZERO);
        list->ExecuteIndirect(draw_signature, 1, args_buffer, sizeof(Command), nullptr, 0);
        list->SetPredication(nullptr, 0, D3D12_PREDICATION_OP_EQUAL_ZERO);

        D3D12_RESOURCE_BARRIER to_present = to_target;
        to_present.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
        to_present.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
        list->ResourceBarrier(1, &to_present);
        CHECK(list->Close());

        ID3D12CommandList* lists[] = {list};
        queue->ExecuteCommandLists(1, lists);
        CHECK(chain->Present(1, 0));

        const UINT64 value = ++fence_value;
        CHECK(queue->Signal(fence, value));
        if (fence->GetCompletedValue() < value) {
            CHECK(fence->SetEventOnCompletion(value, fence_event));
            ME_WaitForSingleObject(fence_event, ME_INFINITE);
        }
    }

    CHECK(ME_SaveBackBufferPNG(chain, out_path));
    std::printf("wrote %s\n", out_path);

    ME_CloseHandle(fence_event);
    fence->Release();
    predicate->Release();
    draw_signature->Release();
    args_buffer->Release();
    args_source->Release();
    index_buffer->Release();
    vertex_buffer->Release();
    list->Release();
    pipeline->Release();
    root_signature->Release();
    signature->Release();
    allocator->Release();
    for (auto* target : targets) {
        target->Release();
    }
    rtv_heap->Release();
    chain->Release();
    chain1->Release();
    queue->Release();
    device->Release();
    adapter->Release();
    factory->Release();
    return 0;
}
