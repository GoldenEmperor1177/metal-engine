// Layered rendering: one render target view over several layers of a texture array, with the
// vertex shader choosing the layer through SV_RenderTargetArrayIndex. Two arrays are drawn into,
// one through a view of all its layers and one through a view of the last two, and every layer is
// read back and checked. The clears go through the layered views too.
#include <d3d12.h>
#include <dxgi1_4.h>
#include <metal_engine.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "layered_shaders.h"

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
constexpr UINT kLayers = 3;
constexpr UINT kPitch = 256;
constexpr UINT kSlot = 2048; // bytes reserved per readback layer

D3D12_RESOURCE_FLAGS render_target_flag() {
    const uint32_t bits = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    D3D12_RESOURCE_FLAGS flags;
    std::memcpy(&flags, &bits, sizeof flags);
    return flags;
}

} // namespace

int main() {
    ME_SetLogCallback(print_diagnostic);
    ID3D12Device* device = nullptr;
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)));
    D3D12_COMMAND_QUEUE_DESC queue_desc = {};
    queue_desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    ID3D12CommandQueue* queue = nullptr;
    CHECK(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)));
    ID3D12CommandAllocator* allocator = nullptr;
    CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)));

    D3D12_ROOT_SIGNATURE_DESC root_desc = {};
    ID3DBlob* signature = nullptr;
    ID3DBlob* errors = nullptr;
    CHECK(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &signature,
                                      &errors));
    ID3D12RootSignature* root_signature = nullptr;
    CHECK(device->CreateRootSignature(0, signature->GetBufferPointer(), signature->GetBufferSize(),
                                      IID_PPV_ARGS(&root_signature)));
    D3D12_GRAPHICS_PIPELINE_STATE_DESC pso_desc = {};
    pso_desc.pRootSignature = root_signature;
    pso_desc.VS = {kLayeredVS, kLayeredVSSize};
    pso_desc.PS = {kLayeredPS, kLayeredPSSize};
    pso_desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    pso_desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    pso_desc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    pso_desc.SampleMask = UINT_MAX;
    pso_desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pso_desc.NumRenderTargets = 1;
    pso_desc.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
    pso_desc.SampleDesc.Count = 1;
    ID3D12PipelineState* pipeline = nullptr;
    CHECK(device->CreateGraphicsPipelineState(&pso_desc, IID_PPV_ARGS(&pipeline)));

    D3D12_HEAP_PROPERTIES default_heap = {};
    default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_HEAP_PROPERTIES readback_heap = {};
    readback_heap.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC texture_desc = {};
    texture_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    texture_desc.Width = kSize;
    texture_desc.Height = kSize;
    texture_desc.DepthOrArraySize = kLayers;
    texture_desc.MipLevels = 1;
    texture_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    texture_desc.SampleDesc.Count = 1;
    texture_desc.Flags = render_target_flag();
    ID3D12Resource* textures[2] = {};
    for (auto& texture : textures) {
        CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &texture_desc,
                                              D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr,
                                              IID_PPV_ARGS(&texture)));
    }
    D3D12_RESOURCE_DESC buffer_desc = {};
    buffer_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer_desc.Width = UINT64{2} * kLayers * kSlot;
    buffer_desc.Height = 1;
    buffer_desc.DepthOrArraySize = 1;
    buffer_desc.MipLevels = 1;
    buffer_desc.SampleDesc.Count = 1;
    buffer_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ID3D12Resource* readback = nullptr;
    CHECK(device->CreateCommittedResource(&readback_heap, D3D12_HEAP_FLAG_NONE, &buffer_desc,
                                          D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                          IID_PPV_ARGS(&readback)));

    // Three views: every layer of the first array, every layer of the second, and the last two
    // layers of the second.
    D3D12_DESCRIPTOR_HEAP_DESC rtv_heap_desc = {};
    rtv_heap_desc.NumDescriptors = 3;
    rtv_heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    ID3D12DescriptorHeap* rtv_heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&rtv_heap_desc, IID_PPV_ARGS(&rtv_heap)));
    const UINT step = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    D3D12_CPU_DESCRIPTOR_HANDLE rtv[3];
    for (UINT i = 0; i < 3; ++i) {
        rtv[i] = rtv_heap->GetCPUDescriptorHandleForHeapStart();
        rtv[i].ptr += size_t{i} * step;
    }
    D3D12_RENDER_TARGET_VIEW_DESC view = {};
    view.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    view.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DARRAY;
    view.Texture2DArray.FirstArraySlice = 0;
    view.Texture2DArray.ArraySize = kLayers;
    device->CreateRenderTargetView(textures[0], &view, rtv[0]);
    device->CreateRenderTargetView(textures[1], &view, rtv[1]);
    view.Texture2DArray.FirstArraySlice = 1;
    view.Texture2DArray.ArraySize = UINT_MAX; // from the second layer to the end
    device->CreateRenderTargetView(textures[1], &view, rtv[2]);

    const float gray[4] = {0.25f, 0.25f, 0.25f, 1.0f};
    const D3D12_VIEWPORT viewport = {0, 0, float(kSize), float(kSize), 0, 1};
    const D3D12_RECT scissor = {0, 0, LONG(kSize), LONG(kSize)};

    ID3D12GraphicsCommandList* list = nullptr;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, pipeline,
                                    IID_PPV_ARGS(&list)));
    list->SetGraphicsRootSignature(root_signature);
    list->RSSetViewports(1, &viewport);
    list->RSSetScissorRects(1, &scissor);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    // The clear covers every layer of the view.
    list->ClearRenderTargetView(rtv[0], gray, 0, nullptr);
    list->ClearRenderTargetView(rtv[1], gray, 0, nullptr);
    list->OMSetRenderTargets(1, &rtv[0], FALSE, nullptr);
    list->DrawInstanced(3, kLayers, 0, 0);
    list->OMSetRenderTargets(1, &rtv[2], FALSE, nullptr);
    list->DrawInstanced(3, kLayers - 1, 0, 0);
    for (UINT t = 0; t < 2; ++t) {
        D3D12_RESOURCE_BARRIER barrier = {};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition.pResource = textures[t];
        barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
        barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
        list->ResourceBarrier(1, &barrier);
        for (UINT layer = 0; layer < kLayers; ++layer) {
            D3D12_TEXTURE_COPY_LOCATION destination = {};
            destination.pResource = readback;
            destination.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            destination.PlacedFootprint.Offset = UINT64{t * kLayers + layer} * kSlot;
            destination.PlacedFootprint.Footprint = {DXGI_FORMAT_R8G8B8A8_UNORM, kSize, kSize, 1,
                                                     kPitch};
            D3D12_TEXTURE_COPY_LOCATION source = {};
            source.pResource = textures[t];
            source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            source.SubresourceIndex = layer;
            list->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
        }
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

    const unsigned char* pixels = nullptr;
    CHECK(
        readback->Map(0, nullptr, reinterpret_cast<void**>(const_cast<unsigned char**>(&pixels))));
    // The pixel shader colors layer N with red, green or blue; gray is the clear color.
    const unsigned char red[4] = {255, 0, 0, 255};
    const unsigned char green[4] = {0, 255, 0, 255};
    const unsigned char blue[4] = {0, 0, 255, 255};
    const unsigned char clear[4] = {64, 64, 64, 255};
    // The first array: layer N holds the triangle of instance N. The second array was drawn
    // through the view of its last two layers: layer 0 is untouched, layer 1 holds instance 0,
    // layer 2 holds instance 1.
    const unsigned char* inside[2][3] = {{red, green, blue}, {clear, red, green}};
    UINT wrong = 0;
    for (UINT t = 0; t < 2; ++t) {
        for (UINT layer = 0; layer < kLayers; ++layer) {
            const unsigned char* base = pixels + size_t{t * kLayers + layer} * kSlot;
            const unsigned char* middle = base + size_t{4} * kPitch + size_t{4} * 4;
            const unsigned char* corner = base;
            wrong += std::memcmp(middle, inside[t][layer], 4) != 0 ? 1 : 0;
            wrong += std::memcmp(corner, clear, 4) != 0 ? 1 : 0;
        }
    }
    std::printf("layered: %u of %u checked pixels wrong\n", wrong, 2 * kLayers * 2);
    readback->Unmap(0, nullptr);

    ME_CloseHandle(fence_event);
    fence->Release();
    list->Release();
    rtv_heap->Release();
    readback->Release();
    textures[0]->Release();
    textures[1]->Release();
    pipeline->Release();
    root_signature->Release();
    signature->Release();
    allocator->Release();
    queue->Release();
    device->Release();
    return wrong == 0 ? 0 : 1;
}
