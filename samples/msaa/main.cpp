// Draws a triangle into a four-sample render target, resolves it into the back buffer, and writes
// the presented frame to a PNG. The triangle edges show the sample coverage.
#include <d3d12.h>
#include <dxgi1_4.h>
#include <metal_engine.h>

#include <cstdio>
#include <cstring>
#include <utility>

#include "triangle_shaders.h"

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
    float position[3];
    float color[4];
};

void print_diagnostic(const char* message) {
    std::fprintf(stderr, "metal-engine: %s\n", message);
}

} // namespace

int main(int argc, char** argv) {
    const char* out_path = argc > 1 ? argv[1] : "msaa.png";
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
    heap_desc.NumDescriptors = frame_count + 1;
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

    D3D12_HEAP_PROPERTIES default_heap = {};
    default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC msaa_desc = {};
    msaa_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    msaa_desc.Width = width;
    msaa_desc.Height = height;
    msaa_desc.DepthOrArraySize = 1;
    msaa_desc.MipLevels = 1;
    msaa_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    msaa_desc.SampleDesc.Count = 4;
    msaa_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    ID3D12Resource* msaa_target = nullptr;
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &msaa_desc,
                                          D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr,
                                          IID_PPV_ARGS(&msaa_target)));
    device->CreateRenderTargetView(msaa_target, nullptr, handle);
    const D3D12_CPU_DESCRIPTOR_HANDLE msaa_rtv = handle;

    ID3D12CommandAllocator* allocator = nullptr;
    CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)));

    D3D12_ROOT_SIGNATURE_DESC root_desc = {};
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
                                               {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 12,
                                                D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0}};
    D3D12_GRAPHICS_PIPELINE_STATE_DESC pso_desc = {};
    pso_desc.InputLayout = {layout, 2};
    pso_desc.pRootSignature = root_signature;
    pso_desc.VS = {kTriangleVS, kTriangleVSSize};
    pso_desc.PS = {kTrianglePS, kTrianglePSSize};
    pso_desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    pso_desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    pso_desc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    pso_desc.SampleMask = UINT_MAX;
    pso_desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pso_desc.NumRenderTargets = 1;
    pso_desc.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
    pso_desc.SampleDesc.Count = 4;
    ID3D12PipelineState* pipeline = nullptr;
    CHECK(device->CreateGraphicsPipelineState(&pso_desc, IID_PPV_ARGS(&pipeline)));

    ID3D12GraphicsCommandList* list = nullptr;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, pipeline,
                                    IID_PPV_ARGS(&list)));
    CHECK(list->Close());

    const float aspect = static_cast<float>(width) / static_cast<float>(height);
    const Vertex vertices[] = {{{0.0f, 0.6f * aspect, 0.0f}, {1.0f, 1.0f, 1.0f, 1.0f}},
                               {{0.6f, -0.6f * aspect, 0.0f}, {1.0f, 1.0f, 1.0f, 1.0f}},
                               {{-0.6f, -0.6f * aspect, 0.0f}, {1.0f, 1.0f, 1.0f, 1.0f}}};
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
        list->RSSetViewports(1, &viewport);
        list->RSSetScissorRects(1, &scissor);

        D3D12_RESOURCE_BARRIER to_target = {};
        to_target.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        to_target.Transition.pResource = targets[index];
        to_target.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
        to_target.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
        to_target.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        list->ResourceBarrier(1, &to_target);

        list->OMSetRenderTargets(1, &msaa_rtv, FALSE, nullptr);
        const float clear_color[4] = {0.0f, 0.2f, 0.4f, 1.0f};
        list->ClearRenderTargetView(msaa_rtv, clear_color, 0, nullptr);
        list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        list->IASetVertexBuffers(0, 1, &vertex_view);
        list->DrawInstanced(3, 1, 0, 0);
        // The resolve reads the multisampled texture and writes the back buffer, each in the state
        // D3D12 requires for it.
        D3D12_RESOURCE_BARRIER before_resolve[2] = {to_target, to_target};
        before_resolve[0].Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
        before_resolve[0].Transition.StateAfter = D3D12_RESOURCE_STATE_RESOLVE_DEST;
        before_resolve[1].Transition.pResource = msaa_target;
        before_resolve[1].Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
        before_resolve[1].Transition.StateAfter = D3D12_RESOURCE_STATE_RESOLVE_SOURCE;
        list->ResourceBarrier(2, before_resolve);
        list->ResolveSubresource(targets[index], 0, msaa_target, 0, DXGI_FORMAT_R8G8B8A8_UNORM);

        D3D12_RESOURCE_BARRIER after_resolve[2] = {before_resolve[0], before_resolve[1]};
        for (D3D12_RESOURCE_BARRIER& barrier : after_resolve) {
            std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
        }
        after_resolve[0].Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
        list->ResourceBarrier(2, after_resolve);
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
    vertex_buffer->Release();
    list->Release();
    pipeline->Release();
    msaa_target->Release();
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
