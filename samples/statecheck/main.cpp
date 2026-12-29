// State that changes the picture and is easy to drop without anyone noticing: the second viewport
// and scissor rectangle, everything ClearState resets, clears of part of a target and the
// pipeline's sample mask. Pixels are read back and compared with
// what Direct3D 12 defines.
#include <d3d12.h>
#include <dxgi1_4.h>
#include <metal_engine.h>

#include <cstdint>
#include <cstdio>
#include <cstring>

#ifdef ME_DXBC
#include "statecheck_dxbc_shaders.h"
#else
#include "statecheck_shaders.h"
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
constexpr UINT kTargets = 4;
constexpr UINT kRow = 256; // 64 texels of four bytes
constexpr uint32_t kBlack = 0xff000000;
constexpr uint32_t kGreen = 0xff00ff00;

void print_diagnostic(const char* message) {
    std::fprintf(stderr, "metal-engine: %s\n", message);
}

// One pixel and the color it has to have.
struct Expected {
    const char* name;
    UINT target;
    UINT x;
    UINT y;
    uint32_t color;
};

const Expected kExpected[] = {
    {"first viewport, top", 0, 16, 16, kGreen},
    {"first viewport, bottom", 0, 16, 48, kGreen},
    {"second viewport, inside its rectangle", 0, 48, 16, kGreen},
    {"second viewport, below its rectangle", 0, 48, 48, kBlack},
    {"drawn after ClearState, blend factor back to one", 1, 16, 16, kGreen},
    {"drawn with no target bound", 1, 48, 48, kBlack},
    {"blend factor never set", 1, 16, 48, kGreen},
    {"cleared inside the first rectangle", 2, 8, 8, kGreen},
    {"cleared inside the second rectangle", 2, 56, 56, kGreen},
    {"outside both rectangles", 2, 32, 8, kBlack},
    {"a sample mask that leaves the sample out", 2, 40, 40, kBlack},
    {"a sample mask that keeps it", 2, 24, 40, kGreen},
    {"depth and stencil both left by the clears", 3, 8, 8, kGreen},
    {"depth cleared in its rectangle only", 3, 56, 8, kBlack},
    {"stencil cleared in its rectangle only", 3, 8, 56, kBlack},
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

    D3D12_ROOT_PARAMETER parameter = {};
    parameter.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameter.Constants = {0, 0, 4};
    D3D12_ROOT_SIGNATURE_DESC root_desc = {};
    root_desc.NumParameters = 1;
    root_desc.pParameters = &parameter;
    ID3DBlob* blob = nullptr;
    CHECK(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, nullptr));
    ID3D12RootSignature* root = nullptr;
    CHECK(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                      IID_PPV_ARGS(&root)));
    blob->Release();

    D3D12_GRAPHICS_PIPELINE_STATE_DESC pso = {};
    pso.pRootSignature = root;
    pso.VS = {kStateCheckVS, kStateCheckVSSize};
    pso.PS = {kStateCheckPS, kStateCheckPSSize};
    pso.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    pso.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    pso.RasterizerState.DepthClipEnable = TRUE;
    pso.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    pso.SampleMask = 0xFFFFFFFF;
    pso.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pso.NumRenderTargets = 1;
    pso.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
    pso.SampleDesc.Count = 1;
    ID3D12PipelineState* plain = nullptr;
    CHECK(device->CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&plain)));
    // Takes the source times the blend factor, so a factor left at zero draws black.
    pso.BlendState.RenderTarget[0].BlendEnable = TRUE;
    pso.BlendState.RenderTarget[0].SrcBlend = D3D12_BLEND_BLEND_FACTOR;
    pso.BlendState.RenderTarget[0].DestBlend = D3D12_BLEND_ZERO;
    pso.BlendState.RenderTarget[0].BlendOp = D3D12_BLEND_OP_ADD;
    pso.BlendState.RenderTarget[0].SrcBlendAlpha = D3D12_BLEND_ONE;
    pso.BlendState.RenderTarget[0].DestBlendAlpha = D3D12_BLEND_ZERO;
    pso.BlendState.RenderTarget[0].BlendOpAlpha = D3D12_BLEND_OP_ADD;
    ID3D12PipelineState* factored = nullptr;
    CHECK(device->CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&factored)));
    // With one sample, a mask without its first bit writes nothing.
    pso.BlendState.RenderTarget[0].BlendEnable = FALSE;
    pso.SampleMask = 0xFFFFFFFE;
    ID3D12PipelineState* masked_out = nullptr;
    CHECK(device->CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&masked_out)));
    pso.SampleMask = 1;
    ID3D12PipelineState* masked_in = nullptr;
    CHECK(device->CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&masked_in)));
    // Draws where the depth is above a half and the stencil is one.
    pso.SampleMask = 0xFFFFFFFF;
    pso.DepthStencilState.DepthEnable = TRUE;
    pso.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
    pso.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
    pso.DepthStencilState.StencilEnable = TRUE;
    pso.DepthStencilState.StencilReadMask = 0xff;
    const D3D12_DEPTH_STENCILOP_DESC equal = {D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP,
                                              D3D12_STENCIL_OP_KEEP, D3D12_COMPARISON_FUNC_EQUAL};
    pso.DepthStencilState.FrontFace = equal;
    pso.DepthStencilState.BackFace = equal;
    pso.DSVFormat = DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
    ID3D12PipelineState* tested = nullptr;
    CHECK(device->CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&tested)));

    D3D12_HEAP_PROPERTIES default_heap = {};
    default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_HEAP_PROPERTIES readback_heap = {};
    readback_heap.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_DESCRIPTOR_HEAP_DESC heap_desc = {};
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    heap_desc.NumDescriptors = kTargets;
    ID3D12DescriptorHeap* rtv_heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&rtv_heap)));
    const UINT step = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    ID3D12Resource* target[kTargets] = {};
    D3D12_CPU_DESCRIPTOR_HANDLE rtv[kTargets] = {};
    for (UINT i = 0; i < kTargets; ++i) {
        D3D12_RESOURCE_DESC d = {};
        d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        d.Width = kSize;
        d.Height = kSize;
        d.DepthOrArraySize = 1;
        d.MipLevels = 1;
        d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        d.SampleDesc.Count = 1;
        d.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &d,
                                              D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr,
                                              IID_PPV_ARGS(&target[i])));
        rtv[i] = rtv_heap->GetCPUDescriptorHandleForHeapStart();
        rtv[i].ptr += SIZE_T{i} * step;
        device->CreateRenderTargetView(target[i], nullptr, rtv[i]);
    }
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
    heap_desc.NumDescriptors = 1;
    ID3D12DescriptorHeap* dsv_heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&dsv_heap)));
    D3D12_RESOURCE_DESC depth_desc = {};
    depth_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    depth_desc.Width = kSize;
    depth_desc.Height = kSize;
    depth_desc.DepthOrArraySize = 1;
    depth_desc.MipLevels = 1;
    depth_desc.Format = DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
    depth_desc.SampleDesc.Count = 1;
    depth_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    ID3D12Resource* depth = nullptr;
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &depth_desc,
                                          D3D12_RESOURCE_STATE_DEPTH_WRITE, nullptr,
                                          IID_PPV_ARGS(&depth)));
    const D3D12_CPU_DESCRIPTOR_HANDLE dsv = dsv_heap->GetCPUDescriptorHandleForHeapStart();
    device->CreateDepthStencilView(depth, nullptr, dsv);
    D3D12_RESOURCE_DESC buffer = {};
    buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer.Width = UINT64{kRow} * kSize * kTargets;
    buffer.Height = 1;
    buffer.DepthOrArraySize = 1;
    buffer.MipLevels = 1;
    buffer.SampleDesc.Count = 1;
    buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ID3D12Resource* readback = nullptr;
    CHECK(device->CreateCommittedResource(&readback_heap, D3D12_HEAP_FLAG_NONE, &buffer,
                                          D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                          IID_PPV_ARGS(&readback)));

    ID3D12GraphicsCommandList* list = nullptr;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, nullptr,
                                    IID_PPV_ARGS(&list)));
    const float black[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    const float green[4] = {0.0f, 1.0f, 0.0f, 1.0f};
    const D3D12_VIEWPORT whole = {0.0f, 0.0f, 64.0f, 64.0f, 0.0f, 1.0f};
    const D3D12_RECT whole_rect = {0, 0, 64, 64};
    for (UINT i = 0; i < kTargets; ++i) {
        list->ClearRenderTargetView(rtv[i], black, 0, nullptr);
    }
    auto prepare = [&] {
        list->SetGraphicsRootSignature(root);
        list->SetGraphicsRoot32BitConstants(0, 4, green, 0);
        list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    };

    prepare();
    list->SetPipelineState(plain);
    list->OMSetRenderTargets(1, &rtv[0], FALSE, nullptr);
    const D3D12_VIEWPORT halves[2] = {{0.0f, 0.0f, 32.0f, 64.0f, 0.0f, 1.0f},
                                      {32.0f, 0.0f, 32.0f, 64.0f, 0.0f, 1.0f}};
    const D3D12_RECT rects[2] = {{0, 0, 32, 64}, {32, 0, 64, 32}};
    list->RSSetViewports(2, halves);
    list->RSSetScissorRects(2, rects);
    list->DrawInstanced(3, 2, 0, 0);

    // No list up to here has named a blend factor: it is one in every channel.
    list->SetPipelineState(factored);
    const D3D12_VIEWPORT lower = {0.0f, 32.0f, 32.0f, 32.0f, 0.0f, 1.0f};
    list->RSSetViewports(1, &lower);
    list->RSSetScissorRects(1, &whole_rect);
    list->OMSetRenderTargets(1, &rtv[1], FALSE, nullptr);
    list->DrawInstanced(3, 1, 0, 0);

    const float nothing[4] = {};
    list->OMSetBlendFactor(nothing);
    list->ClearState(factored);
    // Nothing is bound now: this draw has nowhere to go.
    prepare();
    list->RSSetViewports(1, &whole);
    list->RSSetScissorRects(1, &whole_rect);
    list->DrawInstanced(3, 1, 0, 0);
    const D3D12_VIEWPORT corner = {0.0f, 0.0f, 32.0f, 32.0f, 0.0f, 1.0f};
    list->RSSetViewports(1, &corner);
    list->OMSetRenderTargets(1, &rtv[1], FALSE, nullptr);
    list->DrawInstanced(3, 1, 0, 0);

    const D3D12_RECT corners[2] = {{0, 0, 16, 16}, {48, 48, 64, 64}};
    list->ClearRenderTargetView(rtv[2], green, 2, corners);
    list->OMSetRenderTargets(1, &rtv[2], FALSE, nullptr);
    list->RSSetViewports(1, &whole);
    const D3D12_RECT left = {16, 32, 32, 48};
    const D3D12_RECT right = {32, 32, 48, 48};
    list->RSSetScissorRects(1, &right);
    list->SetPipelineState(masked_out);
    list->DrawInstanced(3, 1, 0, 0);
    list->RSSetScissorRects(1, &left);
    list->SetPipelineState(masked_in);
    list->DrawInstanced(3, 1, 0, 0);

    const D3D12_CLEAR_FLAGS both = D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL;
    const D3D12_RECT top_right = {32, 0, 64, 32};
    const D3D12_RECT bottom_left = {0, 32, 32, 64};
    list->ClearDepthStencilView(dsv, both, 1.0f, 1, 0, nullptr);
    list->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, 0.0f, 0, 1, &top_right);
    list->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_STENCIL, 0.0f, 0, 1, &bottom_left);
    list->OMSetRenderTargets(1, &rtv[3], FALSE, &dsv);
    list->RSSetScissorRects(1, &whole_rect);
    list->OMSetStencilRef(1);
    list->SetPipelineState(tested);
    list->DrawInstanced(3, 1, 0, 0);

    for (UINT i = 0; i < kTargets; ++i) {
        D3D12_RESOURCE_BARRIER barrier = {};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition.pResource = target[i];
        barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
        barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
        list->ResourceBarrier(1, &barrier);
        D3D12_TEXTURE_COPY_LOCATION from = {};
        from.pResource = target[i];
        from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        D3D12_TEXTURE_COPY_LOCATION to = {};
        to.pResource = readback;
        to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        to.PlacedFootprint.Offset = UINT64{kRow} * kSize * i;
        to.PlacedFootprint.Footprint = {DXGI_FORMAT_R8G8B8A8_UNORM, kSize, kSize, 1, kRow};
        list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
    }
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

    void* mapped = nullptr;
    CHECK(readback->Map(0, nullptr, &mapped));
    const auto* bytes = static_cast<const unsigned char*>(mapped);
    UINT wrong = 0;
    UINT total = 0;
    for (const Expected& e : kExpected) {
        uint32_t pixel;
        std::memcpy(&pixel,
                    bytes + size_t{kRow} * (size_t{kSize} * e.target + e.y) + size_t{e.x} * 4, 4);
        ++total;
        if (pixel != e.color) {
            std::printf("statecheck: %s: %08x, expected %08x\n", e.name, pixel, e.color);
            ++wrong;
        }
    }
    std::printf("statecheck: %u of %u values wrong\n", wrong, total);
    readback->Unmap(0, nullptr);

    ME_CloseHandle(fence_event);
    fence->Release();
    list->Release();
    rtv_heap->Release();
    readback->Release();
    for (auto* texture : target) {
        texture->Release();
    }
    tested->Release();
    depth->Release();
    dsv_heap->Release();
    masked_in->Release();
    masked_out->Release();
    factored->Release();
    plain->Release();
    root->Release();
    allocator->Release();
    queue->Release();
    device->Release();
    return wrong == 0 ? 0 : 1;
}
