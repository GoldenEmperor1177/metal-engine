// Separate stencil masks for the front and the back face (D3D12_DEPTH_STENCIL_DESC2): a front
// face writes the low four bits of the stencil and a back face the high four. Two draws that
// test the stencil for equal then show which half got which value.
#include <d3d12.h>
#include <metal_engine.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#ifdef ME_NATIVE_D3D12
// The headers of the toolchain that builds the samples for Windows have no
// D3D12_DEPTH_STENCIL_DESC2.
int main() {
    std::printf("stencilfaces: this build has no D3D12_DEPTH_STENCIL_DESC2, nothing to check\n");
    return 0;
}
#else
#include "stencilfaces_shaders.h"

#define CHECK(expr)                                                                                \
    do {                                                                                           \
        const HRESULT hr_ = (expr);                                                                \
        if (FAILED(hr_)) {                                                                         \
            std::fprintf(stderr, "%s failed: 0x%08x\n", #expr, (unsigned)hr_);                     \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)

namespace {

template <typename T, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE kType> struct alignas(void*) Sub {
    D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type = kType;
    T data{};
};

struct Stream {
    Sub<ID3D12RootSignature*, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE> root;
    Sub<D3D12_SHADER_BYTECODE, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VS> vs;
    Sub<D3D12_SHADER_BYTECODE, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS> ps;
    Sub<D3D12_RASTERIZER_DESC, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER> rasterizer;
    Sub<D3D12_DEPTH_STENCIL_DESC2, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL2> depth;
    Sub<DXGI_FORMAT, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL_FORMAT> depth_format;
    Sub<D3D12_RT_FORMAT_ARRAY, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS> targets;
    Sub<D3D12_PRIMITIVE_TOPOLOGY_TYPE, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PRIMITIVE_TOPOLOGY>
        topology;
};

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
    D3D12_FEATURE_DATA_D3D12_OPTIONS14 options14 = {};
    if (SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS14, &options14,
                                              sizeof(options14))) &&
        !options14.IndependentFrontAndBackStencilRefMaskSupported) {
        std::printf("this device has no separate stencil masks\n");
        return 0;
    }
    D3D12_COMMAND_QUEUE_DESC queue_desc = {};
    ID3D12CommandQueue* queue = nullptr;
    CHECK(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)));
    ID3D12CommandAllocator* allocator = nullptr;
    CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)));

    D3D12_ROOT_PARAMETER parameter = {};
    parameter.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameter.Constants.Num32BitValues = 4;
    parameter.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_ROOT_SIGNATURE_DESC root_desc = {};
    root_desc.NumParameters = 1;
    root_desc.pParameters = &parameter;
    ID3DBlob* blob = nullptr;
    CHECK(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, nullptr));
    ID3D12RootSignature* root = nullptr;
    CHECK(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                      IID_PPV_ARGS(&root)));
    blob->Release();

    ID3D12Device2* device2 = nullptr;
    CHECK(device->QueryInterface(IID_PPV_ARGS(&device2)));
    auto make = [&](const D3D12_DEPTH_STENCIL_DESC2& depth, ID3D12PipelineState** out) {
        Stream stream;
        stream.root.data = root;
        stream.vs.data = {kStencilFacesVS, kStencilFacesVSSize};
        stream.ps.data = {kStencilFacesPS, kStencilFacesPSSize};
        stream.rasterizer.data.FillMode = D3D12_FILL_MODE_SOLID;
        stream.rasterizer.data.CullMode = D3D12_CULL_MODE_NONE;
        stream.rasterizer.data.FrontCounterClockwise = TRUE;
        stream.rasterizer.data.DepthClipEnable = TRUE;
        stream.depth.data = depth;
        stream.depth_format.data = DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
        stream.targets.data.NumRenderTargets = 1;
        stream.targets.data.RTFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
        stream.topology.data = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        const D3D12_PIPELINE_STATE_STREAM_DESC desc = {sizeof(stream), &stream};
        return device2->CreatePipelineState(&desc, IID_PPV_ARGS(out));
    };
    // The marking pipeline: every face replaces the stencil with the reference, a front face
    // through the mask 0x0f and a back face through 0xf0.
    D3D12_DEPTH_STENCIL_DESC2 mark = {};
    mark.StencilEnable = TRUE;
    mark.FrontFace = {D3D12_STENCIL_OP_KEEP,
                      D3D12_STENCIL_OP_KEEP,
                      D3D12_STENCIL_OP_REPLACE,
                      D3D12_COMPARISON_FUNC_ALWAYS,
                      0xff,
                      0x0f};
    mark.BackFace = {D3D12_STENCIL_OP_KEEP,
                     D3D12_STENCIL_OP_KEEP,
                     D3D12_STENCIL_OP_REPLACE,
                     D3D12_COMPARISON_FUNC_ALWAYS,
                     0xff,
                     0xf0};
    D3D12_DEPTH_STENCIL_DESC2 test = {};
    test.StencilEnable = TRUE;
    test.FrontFace = {D3D12_STENCIL_OP_KEEP,
                      D3D12_STENCIL_OP_KEEP,
                      D3D12_STENCIL_OP_KEEP,
                      D3D12_COMPARISON_FUNC_EQUAL,
                      0xff,
                      0x00};
    test.BackFace = test.FrontFace;
    ID3D12PipelineState* marking = nullptr;
    ID3D12PipelineState* testing = nullptr;
    CHECK(make(mark, &marking));
    CHECK(make(test, &testing));

    D3D12_HEAP_PROPERTIES default_heap = {};
    default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_HEAP_PROPERTIES readback_heap = {};
    readback_heap.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC picture_desc = {};
    picture_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    picture_desc.Width = kSize;
    picture_desc.Height = kSize;
    picture_desc.DepthOrArraySize = 1;
    picture_desc.MipLevels = 1;
    picture_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    picture_desc.SampleDesc.Count = 1;
    picture_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    ID3D12Resource* picture = nullptr;
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &picture_desc,
                                          D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr,
                                          IID_PPV_ARGS(&picture)));
    D3D12_RESOURCE_DESC depth_desc = picture_desc;
    depth_desc.Format = DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
    depth_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    ID3D12Resource* depth = nullptr;
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &depth_desc,
                                          D3D12_RESOURCE_STATE_DEPTH_WRITE, nullptr,
                                          IID_PPV_ARGS(&depth)));
    D3D12_DESCRIPTOR_HEAP_DESC rtv_desc = {};
    rtv_desc.NumDescriptors = 1;
    rtv_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    ID3D12DescriptorHeap* rtv_heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&rtv_desc, IID_PPV_ARGS(&rtv_heap)));
    D3D12_DESCRIPTOR_HEAP_DESC dsv_desc = rtv_desc;
    dsv_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
    ID3D12DescriptorHeap* dsv_heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&dsv_desc, IID_PPV_ARGS(&dsv_heap)));
    const D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtv_heap->GetCPUDescriptorHandleForHeapStart();
    const D3D12_CPU_DESCRIPTOR_HANDLE dsv = dsv_heap->GetCPUDescriptorHandleForHeapStart();
    device->CreateRenderTargetView(picture, nullptr, rtv);
    device->CreateDepthStencilView(depth, nullptr, dsv);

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
    const float none[4] = {0, 0, 0, 1};
    list->SetGraphicsRoot32BitConstants(0, 4, none, 0);
    list->OMSetStencilRef(0xff);
    list->DrawInstanced(12, 1, 0, 0);
    // The test draws: stencil 0x0f is where the front face was, 0xf0 where the back face was.
    list->SetPipelineState(testing);
    const float green[4] = {0, 1, 0, 1};
    const float blue[4] = {0, 0, 1, 1};
    list->SetGraphicsRoot32BitConstants(0, 4, green, 0);
    list->OMSetStencilRef(0x0f);
    list->DrawInstanced(12, 1, 0, 0);
    list->SetGraphicsRoot32BitConstants(0, 4, blue, 0);
    list->OMSetStencilRef(0xf0);
    list->DrawInstanced(12, 1, 0, 0);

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
    to.PlacedFootprint.Footprint = {DXGI_FORMAT_R8G8B8A8_UNORM, kSize, kSize, 1, kPitch};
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
    for (UINT y = 0; y < kSize; ++y) {
        for (UINT x = 0; x < kSize; ++x) {
            const unsigned char* p = bytes + size_t{y} * kPitch + size_t{x} * 4;
            // The left half is the front face (green), the right half the back face (blue).
            const bool right = x < kSize / 2 ? p[0] == 0 && p[1] == 255 && p[2] == 0
                                             : p[0] == 0 && p[1] == 0 && p[2] == 255;
            if (!right) {
                std::printf("stencilfaces: (%u, %u) is %u %u %u\n", x, y, p[0], p[1], p[2]);
                ++wrong;
            }
        }
    }
    std::printf("stencilfaces: %u pixels wrong\n", wrong);
    readback->Unmap(0, nullptr);

    ME_CloseHandle(fence_event);
    fence->Release();
    list->Release();
    readback->Release();
    dsv_heap->Release();
    rtv_heap->Release();
    depth->Release();
    picture->Release();
    testing->Release();
    marking->Release();
    device2->Release();
    root->Release();
    allocator->Release();
    queue->Release();
    device->Release();
    return wrong == 0 ? 0 : 1;
}
#endif
