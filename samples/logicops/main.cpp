// The 16 logic operations of the output merger: a color is drawn over another with each of them,
// into a column of its own, and the bytes are compared with what the operation gives.
#include <d3d12.h>
#include <metal_engine.h>

#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "logicops_shaders.h"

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

constexpr UINT kOperations = 16;
constexpr UINT kPitch = 256;

// What the operation gives for one byte, the source and the destination being s and d.
uint8_t apply(UINT operation, uint8_t s, uint8_t d) {
    switch (operation) {
    case 0:
        return 0;
    case 1:
        return 0xff;
    case 2:
        return s;
    case 3:
        return static_cast<uint8_t>(~s);
    case 4:
        return d;
    case 5:
        return static_cast<uint8_t>(~d);
    case 6:
        return s & d;
    case 7:
        return static_cast<uint8_t>(~(s & d));
    case 8:
        return s | d;
    case 9:
        return static_cast<uint8_t>(~(s | d));
    case 10:
        return s ^ d;
    case 11:
        return static_cast<uint8_t>(~(s ^ d));
    case 12:
        return s & static_cast<uint8_t>(~d);
    case 13:
        return static_cast<uint8_t>(~s) & d;
    case 14:
        return s | static_cast<uint8_t>(~d);
    default:
        return static_cast<uint8_t>(~s) | d;
    }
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
    ID3DBlob* blob = nullptr;
    CHECK(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, nullptr));
    ID3D12RootSignature* root = nullptr;
    CHECK(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                      IID_PPV_ARGS(&root)));
    blob->Release();

    D3D12_FEATURE_DATA_D3D12_OPTIONS options = {};
    if (FAILED(
            device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &options, sizeof options)) ||
        !options.OutputMergerLogicOp) {
        std::printf(
            "logicops: this GPU has no logic operations on render targets, nothing to check\n");
        return 0;
    }
    ID3D12PipelineState* pipelines[kOperations] = {};
    for (UINT operation = 0; operation < kOperations; ++operation) {
        D3D12_GRAPHICS_PIPELINE_STATE_DESC pso = {};
        pso.pRootSignature = root;
        pso.VS = {kLogicOpsVS, kLogicOpsVSSize};
        pso.PS = {kLogicOpsPS, kLogicOpsPSSize};
        pso.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        pso.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        pso.RasterizerState.DepthClipEnable = TRUE;
        // Direct3D 12 checks the blend factors even when the logic operation is what is used.
        auto& target = pso.BlendState.RenderTarget[0];
        target.SrcBlend = D3D12_BLEND_ONE;
        target.DestBlend = D3D12_BLEND_ZERO;
        target.BlendOp = D3D12_BLEND_OP_ADD;
        target.SrcBlendAlpha = D3D12_BLEND_ONE;
        target.DestBlendAlpha = D3D12_BLEND_ZERO;
        target.BlendOpAlpha = D3D12_BLEND_OP_ADD;
        pso.BlendState.RenderTarget[0].LogicOpEnable = TRUE;
        pso.BlendState.RenderTarget[0].LogicOp = static_cast<D3D12_LOGIC_OP>(operation);
        pso.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        pso.SampleMask = UINT_MAX;
        pso.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        pso.NumRenderTargets = 1;
        // Logic operations are for integer formats on every GPU; 8-bit unsigned normalized ones
        // lack them on some.
        pso.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UINT;
        pso.SampleDesc.Count = 1;
        CHECK(device->CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&pipelines[operation])));
    }

    D3D12_HEAP_PROPERTIES default_heap = {};
    default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_HEAP_PROPERTIES readback_heap = {};
    readback_heap.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC picture_desc = {};
    picture_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    picture_desc.Width = kOperations;
    picture_desc.Height = 1;
    picture_desc.DepthOrArraySize = 1;
    picture_desc.MipLevels = 1;
    picture_desc.Format = DXGI_FORMAT_R8G8B8A8_UINT;
    picture_desc.SampleDesc.Count = 1;
    picture_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    ID3D12Resource* picture = nullptr;
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &picture_desc,
                                          D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr,
                                          IID_PPV_ARGS(&picture)));
    D3D12_DESCRIPTOR_HEAP_DESC heap_desc = {};
    heap_desc.NumDescriptors = 1;
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    ID3D12DescriptorHeap* rtv_heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&rtv_heap)));
    const D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtv_heap->GetCPUDescriptorHandleForHeapStart();
    device->CreateRenderTargetView(picture, nullptr, rtv);
    D3D12_RESOURCE_DESC readback_desc = {};
    readback_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    readback_desc.Width = kPitch;
    readback_desc.Height = 1;
    readback_desc.DepthOrArraySize = 1;
    readback_desc.MipLevels = 1;
    readback_desc.SampleDesc.Count = 1;
    readback_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ID3D12Resource* readback = nullptr;
    CHECK(device->CreateCommittedResource(&readback_heap, D3D12_HEAP_FLAG_NONE, &readback_desc,
                                          D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                          IID_PPV_ARGS(&readback)));

    // The destination: 204 170 85 255.
    const uint8_t destination[4] = {204, 170, 85, 255};
    const uint8_t source[4] = {240, 60, 15, 240};
    const float clear_color[4] = {204.0F, 170.0F, 85.0F,
                                  255.0F}; // an integer format takes them as they are
    ID3D12GraphicsCommandList* list = nullptr;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, pipelines[0],
                                    IID_PPV_ARGS(&list)));
    list->ClearRenderTargetView(rtv, clear_color, 0, nullptr);
    list->SetGraphicsRootSignature(root);
    list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    const D3D12_VIEWPORT viewport = {0, 0, float(kOperations), 1, 0, 1};
    list->RSSetViewports(1, &viewport);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    for (UINT operation = 0; operation < kOperations; ++operation) {
        const D3D12_RECT column = {static_cast<LONG>(operation), 0,
                                   static_cast<LONG>(operation + 1), 1};
        list->RSSetScissorRects(1, &column);
        list->SetPipelineState(pipelines[operation]);
        list->DrawInstanced(3, 1, 0, 0);
    }
    D3D12_RESOURCE_BARRIER barrier = {};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = picture;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
    list->ResourceBarrier(1, &barrier);
    D3D12_TEXTURE_COPY_LOCATION to = {};
    to.pResource = readback;
    to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    to.PlacedFootprint.Footprint = {DXGI_FORMAT_R8G8B8A8_UINT, kOperations, 1, 1, kPitch};
    D3D12_TEXTURE_COPY_LOCATION from = {};
    from.pResource = picture;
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
    for (UINT operation = 0; operation < kOperations; ++operation) {
        const unsigned char* p = bytes + size_t{operation} * 4;
        for (UINT channel = 0; channel < 4; ++channel) {
            const uint8_t want = apply(operation, source[channel], destination[channel]);
            if (p[channel] != want) {
                std::printf("logicops: operation %u channel %u is %u, expected %u\n", operation,
                            channel, p[channel], want);
                ++wrong;
            }
        }
    }
    std::printf("logicops: %u values wrong\n", wrong);
    readback->Unmap(0, nullptr);

    ME_CloseHandle(fence_event);
    fence->Release();
    list->Release();
    readback->Release();
    rtv_heap->Release();
    picture->Release();
    for (auto* pipeline : pipelines) {
        pipeline->Release();
    }
    root->Release();
    allocator->Release();
    queue->Release();
    device->Release();
    return wrong == 0 ? 0 : 1;
}
