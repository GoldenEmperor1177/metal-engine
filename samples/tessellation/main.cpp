// Draws tessellated patches, to compare with Direct3D 12.
#include <d3d12.h>
#include <dxgi1_4.h>
#include <metal_engine.h>

#include <cstdint>
#include <cstdio>
#include <cstring>

#ifdef ME_DXBC
#include "tessellation_dxbc_shaders.h"
#else
#include "tessellation_shaders.h"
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

struct Vertex {
    float position[3];
    float color[3];
};

} // namespace

int main(int argc, char** argv) {
    const char* out_path = argc > 1 ? argv[1] : "tessellation.png";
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

    // The tessellation factor reaches the hull shader as a root constant.
    D3D12_ROOT_PARAMETER parameter = {};
    parameter.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameter.Constants.Num32BitValues = 4;
    parameter.ShaderVisibility = D3D12_SHADER_VISIBILITY_HULL;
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

    const D3D12_INPUT_ELEMENT_DESC layout[] = {{"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,
                                                D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
                                               {"COLOR", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12,
                                                D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
                                               {"OFFSET", 0, DXGI_FORMAT_R32G32_FLOAT, 1, 0,
                                                D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1}};
    D3D12_GRAPHICS_PIPELINE_STATE_DESC pso_desc = {};
    pso_desc.InputLayout = {layout, 3};
    pso_desc.pRootSignature = root_signature;
    pso_desc.VS = {kTessVS, kTessVSSize};
    pso_desc.HS = {kTessHS, kTessHSSize};
    pso_desc.DS = {kTessDS, kTessDSSize};
    pso_desc.PS = {kTessPS, kTessPSSize};
    pso_desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    pso_desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    pso_desc.RasterizerState.DepthClipEnable = TRUE;
    pso_desc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    pso_desc.SampleMask = UINT_MAX;
    pso_desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_PATCH;
    pso_desc.NumRenderTargets = 1;
    pso_desc.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
    pso_desc.SampleDesc.Count = 1;
    ID3D12PipelineState* solid = nullptr;
    CHECK(device->CreateGraphicsPipelineState(&pso_desc, IID_PPV_ARGS(&solid)));
    pso_desc.RasterizerState.FillMode = D3D12_FILL_MODE_WIREFRAME;
    ID3D12PipelineState* wire = nullptr;
    CHECK(device->CreateGraphicsPipelineState(&pso_desc, IID_PPV_ARGS(&wire)));
    // A quad patch with fractional spacing and a value of its own from the hull shader.
    pso_desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    pso_desc.HS = {kTessQuadHS, kTessQuadHSSize};
    pso_desc.DS = {kTessQuadDS, kTessQuadDSSize};
    ID3D12PipelineState* quad = nullptr;
    CHECK(device->CreateGraphicsPipelineState(&pso_desc, IID_PPV_ARGS(&quad)));

    ID3D12GraphicsCommandList* list = nullptr;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, solid,
                                    IID_PPV_ARGS(&list)));
    CHECK(list->Close());

    // Two triangle patches, the first cut into 3 segments an edge and the second, in outline, into
    // 8, and a quad patch, drawn with indices, above them.
    const Vertex vertices[10] = {
        {{-0.85f, -0.9f, 0.0f}, {1.0f, 0.2f, 0.2f}}, {{-0.45f, -0.1f, 0.0f}, {0.2f, 1.0f, 0.2f}},
        {{0.0f, -0.9f, 0.0f}, {0.2f, 0.2f, 1.0f}},   {{0.1f, -0.9f, 0.0f}, {1.0f, 1.0f, 0.2f}},
        {{0.55f, -0.1f, 0.0f}, {0.2f, 1.0f, 1.0f}},  {{0.95f, -0.9f, 0.0f}, {1.0f, 0.2f, 1.0f}},
        {{-0.25f, 0.1f, 0.0f}, {1.0f, 0.2f, 0.2f}},  {{0.25f, 0.1f, 0.0f}, {0.2f, 1.0f, 0.2f}},
        {{0.25f, 0.9f, 0.0f}, {0.2f, 0.2f, 1.0f}},   {{-0.25f, 0.9f, 0.0f}, {1.0f, 1.0f, 0.2f}}};
    // The offsets of three instances: none for the triangles, then one to each side for the quads.
    const float offsets[3][2] = {{0.0f, 0.0f}, {-0.5f, 0.0f}, {0.5f, 0.0f}};
    const uint16_t indices[4] = {0, 1, 2, 3};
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
    D3D12_VERTEX_BUFFER_VIEW vertex_view = {};
    vertex_view.BufferLocation = vertex_buffer->GetGPUVirtualAddress();
    vertex_view.StrideInBytes = sizeof(Vertex);
    vertex_view.SizeInBytes = sizeof(vertices);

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

    D3D12_RESOURCE_DESC offset_desc = buffer_desc;
    offset_desc.Width = sizeof(offsets);
    ID3D12Resource* offset_buffer = nullptr;
    CHECK(device->CreateCommittedResource(&upload_heap, D3D12_HEAP_FLAG_NONE, &offset_desc,
                                          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                          IID_PPV_ARGS(&offset_buffer)));
    CHECK(offset_buffer->Map(0, nullptr, &mapped));
    std::memcpy(mapped, offsets, sizeof(offsets));
    offset_buffer->Unmap(0, nullptr);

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
    args_desc.Width = 32;
    ID3D12Resource* args_source = nullptr;
    CHECK(device->CreateCommittedResource(&upload_heap, D3D12_HEAP_FLAG_NONE, &args_desc,
                                          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                          IID_PPV_ARGS(&args_source)));
    CHECK(args_source->Map(0, nullptr, &mapped));
    const UINT indirect_args[5] = {3, 1, 0, 0};
    std::memcpy(mapped, indirect_args, sizeof(indirect_args));
    args_source->Unmap(0, nullptr);
    D3D12_HEAP_PROPERTIES default_heap = {};
    default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    ID3D12Resource* args_buffer = nullptr;
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &args_desc,
                                          D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                          IID_PPV_ARGS(&args_buffer)));
    D3D12_INDIRECT_ARGUMENT_DESC argument = {};
    argument.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW;
    D3D12_COMMAND_SIGNATURE_DESC signature_desc = {};
    signature_desc.ByteStride = 20;
    signature_desc.NumArgumentDescs = 1;
    signature_desc.pArgumentDescs = &argument;
    ID3D12CommandSignature* draw_signature = nullptr;
    CHECK(device->CreateCommandSignature(&signature_desc, nullptr, IID_PPV_ARGS(&draw_signature)));

    D3D12_VERTEX_BUFFER_VIEW offset_view = {};
    offset_view.BufferLocation = offset_buffer->GetGPUVirtualAddress();
    offset_view.StrideInBytes = sizeof(offsets[0]);
    offset_view.SizeInBytes = sizeof(offsets);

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
        CHECK(list->Reset(allocator, solid));

        list->SetGraphicsRootSignature(root_signature);
        if (frame == 0) {
            list->CopyBufferRegion(args_buffer, 0, args_source, 0, 32);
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
        list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_3_CONTROL_POINT_PATCHLIST);
        const D3D12_VERTEX_BUFFER_VIEW views[2] = {vertex_view, offset_view};
        list->IASetVertexBuffers(0, 2, views);
        const float first_factor[4] = {3.0f, 0.0f, 0.0f, 0.0f};
        list->SetGraphicsRoot32BitConstants(0, 4, first_factor, 0);
        // The second triangle, solid, under a predicate that skips it: the wire frame drawn
        // below would show it if it were drawn.
        list->SetPredication(predicate, 0, D3D12_PREDICATION_OP_NOT_EQUAL_ZERO);
        list->DrawInstanced(3, 1, 3, 0);
        // The first, under a predicate that lets it through.
        list->SetPredication(predicate, 8, D3D12_PREDICATION_OP_NOT_EQUAL_ZERO);
        list->ExecuteIndirect(draw_signature, 1, args_buffer, 0, nullptr, 0);
        list->SetPredication(nullptr, 0, D3D12_PREDICATION_OP_EQUAL_ZERO);
        const float second_factor[4] = {8.0f, 0.0f, 0.0f, 0.0f};
        list->SetPipelineState(wire);
        list->SetGraphicsRoot32BitConstants(0, 4, second_factor, 0);
        list->DrawInstanced(3, 1, 3, 0);
        const float quad_factor[4] = {5.5f, 8.0f, 0.1f, 0.0f};
        list->SetPipelineState(quad);
        list->SetGraphicsRoot32BitConstants(0, 4, quad_factor, 0);
        list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_4_CONTROL_POINT_PATCHLIST);
        list->IASetIndexBuffer(&index_view);
        list->DrawIndexedInstanced(4, 2, 0, 6, 1);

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
    offset_buffer->Release();
    vertex_buffer->Release();
    quad->Release();
    index_buffer->Release();
    wire->Release();
    solid->Release();
    list->Release();
    root_signature->Release();
    signature->Release();
    allocator->Release();
    for (UINT i = 0; i < frame_count; ++i) {
        targets[i]->Release();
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
