// A sample mask on a pipeline with no pixel shader: a four-sample target whose stencil is
// written through the mask 0b0101 (two of the four samples), then painted red where the stencil
// matches. After the resolve every pixel is half red.
#include <d3d12.h>
#include <metal_engine.h>

#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

#include "samplemask_shaders.h"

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

constexpr UINT kSize = 8;
constexpr UINT kPitch = 256;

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
    ID3DBlob* blob = nullptr;
    CHECK(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, nullptr));
    ID3D12RootSignature* root = nullptr;
    CHECK(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                      IID_PPV_ARGS(&root)));
    blob->Release();

    auto make = [&](bool with_pixel_shader, ID3D12PipelineState** out) {
        D3D12_GRAPHICS_PIPELINE_STATE_DESC pso = {};
        pso.pRootSignature = root;
        pso.VS = {kSampleMaskVS, kSampleMaskVSSize};
        if (with_pixel_shader) {
            pso.PS = {kSampleMaskPS, kSampleMaskPSSize};
        }
        pso.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        pso.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        pso.RasterizerState.DepthClipEnable = TRUE;
        pso.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        pso.DepthStencilState.StencilEnable = TRUE;
        pso.DepthStencilState.StencilReadMask = 0xff;
        pso.DepthStencilState.StencilWriteMask = with_pixel_shader ? 0 : 0xff;
        const D3D12_DEPTH_STENCILOP_DESC face = {
            D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP,
            with_pixel_shader ? D3D12_STENCIL_OP_KEEP : D3D12_STENCIL_OP_REPLACE,
            with_pixel_shader ? D3D12_COMPARISON_FUNC_EQUAL : D3D12_COMPARISON_FUNC_ALWAYS};
        pso.DepthStencilState.FrontFace = face;
        pso.DepthStencilState.BackFace = face;
        pso.DSVFormat = DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
        // The painting pass lets every sample through; the marking pass only samples 0 and 2.
        pso.SampleMask = with_pixel_shader ? UINT_MAX : 0x5;
        pso.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        pso.NumRenderTargets = 1;
        pso.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
        pso.SampleDesc.Count = 4;
        return device->CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(out));
    };
    ID3D12PipelineState* marking = nullptr;
    ID3D12PipelineState* painting = nullptr;
    CHECK(make(false, &marking));
    CHECK(make(true, &painting));

    D3D12_HEAP_PROPERTIES default_heap = {};
    default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_HEAP_PROPERTIES readback_heap = {};
    readback_heap.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC color_desc = {};
    color_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    color_desc.Width = kSize;
    color_desc.Height = kSize;
    color_desc.DepthOrArraySize = 1;
    color_desc.MipLevels = 1;
    color_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    color_desc.SampleDesc.Count = 4;
    color_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    D3D12_RESOURCE_DESC depth_desc = color_desc;
    depth_desc.Format = DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
    depth_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    D3D12_RESOURCE_DESC resolved_desc = color_desc;
    resolved_desc.SampleDesc.Count = 1;
    ID3D12Resource* color = nullptr;
    ID3D12Resource* depth = nullptr;
    ID3D12Resource* resolved = nullptr;
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &color_desc,
                                          D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr,
                                          IID_PPV_ARGS(&color)));
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &depth_desc,
                                          D3D12_RESOURCE_STATE_DEPTH_WRITE, nullptr,
                                          IID_PPV_ARGS(&depth)));
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &resolved_desc,
                                          D3D12_RESOURCE_STATE_RESOLVE_DEST, nullptr,
                                          IID_PPV_ARGS(&resolved)));
    D3D12_DESCRIPTOR_HEAP_DESC heap_desc = {};
    heap_desc.NumDescriptors = 1;
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    ID3D12DescriptorHeap* rtv_heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&rtv_heap)));
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
    ID3D12DescriptorHeap* dsv_heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&dsv_heap)));
    const D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtv_heap->GetCPUDescriptorHandleForHeapStart();
    const D3D12_CPU_DESCRIPTOR_HANDLE dsv = dsv_heap->GetCPUDescriptorHandleForHeapStart();
    D3D12_RENDER_TARGET_VIEW_DESC rtv_desc = {};
    rtv_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    rtv_desc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DMS;
    device->CreateRenderTargetView(color, &rtv_desc, rtv);
    D3D12_DEPTH_STENCIL_VIEW_DESC dsv_desc = {};
    dsv_desc.Format = DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
    dsv_desc.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DMS;
    device->CreateDepthStencilView(depth, &dsv_desc, dsv);

    D3D12_RESOURCE_DESC readback_desc = {};
    readback_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    readback_desc.Width = UINT64{kPitch} * kSize;
    readback_desc.Height = 1;
    readback_desc.DepthOrArraySize = 1;
    readback_desc.MipLevels = 1;
    readback_desc.SampleDesc.Count = 1;
    readback_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ID3D12Resource* readback = nullptr;
    CHECK(device->CreateCommittedResource(&readback_heap, D3D12_HEAP_FLAG_NONE, &readback_desc,
                                          D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                          IID_PPV_ARGS(&readback)));

    ID3D12GraphicsCommandList* list = nullptr;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, marking,
                                    IID_PPV_ARGS(&list)));
    const float black[4] = {0, 0, 0, 1};
    list->ClearRenderTargetView(rtv, black, 0, nullptr);
    list->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, 1.0F, 0, 0, nullptr);
    list->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_STENCIL, 1.0F, 0, 0, nullptr);
    list->OMSetRenderTargets(1, &rtv, FALSE, &dsv);
    list->SetGraphicsRootSignature(root);
    const D3D12_VIEWPORT viewport = {0, 0, float(kSize), float(kSize), 0, 1};
    const D3D12_RECT scissor = {0, 0, LONG(kSize), LONG(kSize)};
    list->RSSetViewports(1, &viewport);
    list->RSSetScissorRects(1, &scissor);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    list->OMSetStencilRef(1);
    list->DrawInstanced(3, 1, 0, 0);
    list->SetPipelineState(painting);
    list->DrawInstanced(3, 1, 0, 0);

    D3D12_RESOURCE_BARRIER barrier = {};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.pResource = color;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_RESOLVE_SOURCE;
    list->ResourceBarrier(1, &barrier);
    list->ResolveSubresource(resolved, 0, color, 0, DXGI_FORMAT_R8G8B8A8_UNORM);
    barrier.Transition.pResource = resolved;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RESOLVE_DEST;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
    list->ResourceBarrier(1, &barrier);
    D3D12_TEXTURE_COPY_LOCATION to = {};
    to.pResource = readback;
    to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    to.PlacedFootprint.Footprint = {DXGI_FORMAT_R8G8B8A8_UNORM, kSize, kSize, 1, kPitch};
    D3D12_TEXTURE_COPY_LOCATION from = {};
    from.pResource = resolved;
    from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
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
    for (UINT y = 0; y < kSize; ++y) {
        for (UINT x = 0; x < kSize; ++x) {
            const unsigned char* p = bytes + size_t{y} * kPitch + size_t{x} * 4;
            // Two samples of four are red: 128 give or take the resolve's rounding.
            if (std::abs(p[0] - 128) > 1 || p[1] != 0 || p[2] != 0) {
                std::printf("samplemask: (%u, %u) is %u %u %u\n", x, y, p[0], p[1], p[2]);
                ++wrong;
            }
        }
    }
    std::printf("samplemask: %u pixels wrong\n", wrong);
    readback->Unmap(0, nullptr);

    ME_CloseHandle(fence_event);
    fence->Release();
    list->Release();
    readback->Release();
    dsv_heap->Release();
    rtv_heap->Release();
    resolved->Release();
    depth->Release();
    color->Release();
    painting->Release();
    marking->Release();
    root->Release();
    allocator->Release();
    queue->Release();
    device->Release();
    return wrong == 0 ? 0 : 1;
}
