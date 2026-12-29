// Depth bias and depth clipping: the same quad drawn under different rasterizer states, with the
// depths that were stored read back and compared with what Direct3D 12 defines.
#include <d3d12.h>
#include <dxgi1_4.h>
#include <metal_engine.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwchar>

#ifdef ME_DXBC
#include "depthbias_dxbc_shaders.h"
#else
#include "depthbias_shaders.h"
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

constexpr UINT kCases = 7;
constexpr UINT kValues = kCases * 2;

void print_diagnostic(const char* message) {
    std::fprintf(stderr, "metal-engine: %s\n", message);
}

D3D12_RESOURCE_DESC buffer_desc(UINT64 size, D3D12_RESOURCE_FLAGS flags) {
    D3D12_RESOURCE_DESC d = {};
    d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    d.Width = size;
    d.Height = 1;
    d.DepthOrArraySize = 1;
    d.MipLevels = 1;
    d.SampleDesc.Count = 1;
    d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    d.Flags = flags;
    return d;
}

// One quad: its depths at the two sides and the rasterizer state it is drawn with.
struct Case {
    const char* name;
    float left;
    float right;
    INT bias[2]; // for D32_FLOAT and D16_UNORM, whose smallest steps differ
    float slope;
    float clamp;
    BOOL clip;
    float expected[2];
};

// The GPU a virtual machine is given takes the request not to clip and clips all the same, so the
// case that needs it cannot be compared there.
bool virtual_gpu() {
    IDXGIFactory4* factory = nullptr;
    IDXGIAdapter1* adapter = nullptr;
    DXGI_ADAPTER_DESC1 desc = {};
    const bool found = SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) &&
                       SUCCEEDED(factory->EnumAdapters1(0, &adapter)) &&
                       SUCCEEDED(adapter->GetDesc1(&desc));
    if (adapter != nullptr) {
        adapter->Release();
    }
    if (factory != nullptr) {
        factory->Release();
    }
    return found && std::wcsstr(desc.Description, L"Paravirtual") != nullptr;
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

    // At a depth of 0.5 the smallest step of D32_FLOAT is 2^-24, and that of D16_UNORM 2^-16. The
    // sloped quad rises by 0.6 over 64 texels.
    constexpr float kStep32 = 1.0f / 16777216.0f;
    constexpr float kStep16 = 1.0f / 65536.0f;
    const float sloped = 0.2f + 0.6f * 32.5f / 64.0f;
    const float slope_bias = 2.0f * 0.6f / 64.0f;
    const Case cases[kCases] = {
        {"no bias", 0.5f, 0.5f, {0, 0}, 0.0f, 0.0f, TRUE, {0.5f, 0.5f}},
        {"bias",
         0.5f,
         0.5f,
         {100000, 655},
         0.0f,
         0.0f,
         TRUE,
         {0.5f + 100000.0f * kStep32, 0.5f + 655.0f * kStep16}},
        {"negative bias",
         0.5f,
         0.5f,
         {-100000, -655},
         0.0f,
         0.0f,
         TRUE,
         {0.5f - 100000.0f * kStep32, 0.5f - 655.0f * kStep16}},
        {"clamped bias", 0.5f, 0.5f, {100000, 655}, 0.0f, 0.002f, TRUE, {0.502f, 0.502f}},
        {"slope scaled",
         0.2f,
         0.8f,
         {0, 0},
         2.0f,
         0.0f,
         TRUE,
         {sloped + slope_bias, sloped + slope_bias}},
        {"beyond, not clipped", 1.5f, 1.5f, {0, 0}, 0.0f, 0.0f, FALSE, {1.0f, 1.0f}},
        {"beyond, clipped", 1.5f, 1.5f, {0, 0}, 0.0f, 0.0f, TRUE, {0.0f, 0.0f}},
    };

    D3D12_DESCRIPTOR_RANGE ranges[2] = {};
    ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    ranges[0].NumDescriptors = 2;
    ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    ranges[1].NumDescriptors = 1;
    ranges[1].OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;
    D3D12_ROOT_PARAMETER parameters[2] = {};
    parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameters[0].Constants = {0, 0, 2};
    parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameters[1].DescriptorTable = {2, ranges};
    D3D12_ROOT_SIGNATURE_DESC root_desc = {};
    root_desc.NumParameters = 2;
    root_desc.pParameters = parameters;
    ID3DBlob* blob = nullptr;
    CHECK(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, nullptr));
    ID3D12RootSignature* root = nullptr;
    CHECK(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                      IID_PPV_ARGS(&root)));
    blob->Release();
    D3D12_COMPUTE_PIPELINE_STATE_DESC compute = {};
    compute.pRootSignature = root;
    compute.CS = {kDepthBiasCS, kDepthBiasCSSize};
    ID3D12PipelineState* read_pipeline = nullptr;
    CHECK(device->CreateComputePipelineState(&compute, IID_PPV_ARGS(&read_pipeline)));

    const DXGI_FORMAT depth_formats[2] = {DXGI_FORMAT_D32_FLOAT, DXGI_FORMAT_D16_UNORM};
    const DXGI_FORMAT typeless[2] = {DXGI_FORMAT_R32_TYPELESS, DXGI_FORMAT_R16_TYPELESS};
    const DXGI_FORMAT read_formats[2] = {DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R16_UNORM};
    ID3D12PipelineState* pipelines[2][kCases] = {};
    for (UINT f = 0; f < 2; ++f) {
        for (UINT i = 0; i < kCases; ++i) {
            D3D12_GRAPHICS_PIPELINE_STATE_DESC pso = {};
            pso.pRootSignature = root;
            pso.VS = {kDepthBiasVS, kDepthBiasVSSize};
            pso.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
            pso.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
            pso.RasterizerState.DepthBias = cases[i].bias[f];
            pso.RasterizerState.SlopeScaledDepthBias = cases[i].slope;
            pso.RasterizerState.DepthBiasClamp = cases[i].clamp;
            pso.RasterizerState.DepthClipEnable = cases[i].clip;
            pso.DepthStencilState.DepthEnable = TRUE;
            pso.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
            pso.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
            pso.SampleMask = 0xFFFFFFFF;
            pso.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
            pso.DSVFormat = depth_formats[f];
            pso.SampleDesc.Count = 1;
            CHECK(device->CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&pipelines[f][i])));
        }
    }

    D3D12_HEAP_PROPERTIES default_heap = {};
    default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_HEAP_PROPERTIES readback_heap = {};
    readback_heap.Type = D3D12_HEAP_TYPE_READBACK;
    ID3D12Resource* depth[2] = {};
    for (UINT f = 0; f < 2; ++f) {
        D3D12_RESOURCE_DESC d = {};
        d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        d.Width = UINT64{64} * kCases;
        d.Height = 64;
        d.DepthOrArraySize = 1;
        d.MipLevels = 1;
        d.Format = typeless[f];
        d.SampleDesc.Count = 1;
        d.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
        CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &d,
                                              D3D12_RESOURCE_STATE_DEPTH_WRITE, nullptr,
                                              IID_PPV_ARGS(&depth[f])));
    }
    const D3D12_RESOURCE_DESC output_desc =
        buffer_desc(UINT64{kValues} * 4, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    ID3D12Resource* output = nullptr;
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &output_desc,
                                          D3D12_RESOURCE_STATE_COMMON, nullptr,
                                          IID_PPV_ARGS(&output)));
    const D3D12_RESOURCE_DESC readback_desc =
        buffer_desc(UINT64{kValues} * 4, D3D12_RESOURCE_FLAG_NONE);
    ID3D12Resource* readback = nullptr;
    CHECK(device->CreateCommittedResource(&readback_heap, D3D12_HEAP_FLAG_NONE, &readback_desc,
                                          D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                          IID_PPV_ARGS(&readback)));

    D3D12_DESCRIPTOR_HEAP_DESC heap_desc = {};
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
    heap_desc.NumDescriptors = 2;
    ID3D12DescriptorHeap* dsv_heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&dsv_heap)));
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heap_desc.NumDescriptors = 3;
    heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    ID3D12DescriptorHeap* heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&heap)));
    D3D12_CPU_DESCRIPTOR_HANDLE dsv[2] = {dsv_heap->GetCPUDescriptorHandleForHeapStart(), {}};
    dsv[1].ptr =
        dsv[0].ptr + device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
    const UINT step =
        device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    D3D12_CPU_DESCRIPTOR_HANDLE slot = heap->GetCPUDescriptorHandleForHeapStart();
    for (UINT f = 0; f < 2; ++f) {
        D3D12_DEPTH_STENCIL_VIEW_DESC view = {};
        view.Format = depth_formats[f];
        view.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
        device->CreateDepthStencilView(depth[f], &view, dsv[f]);
        D3D12_SHADER_RESOURCE_VIEW_DESC srv = {};
        srv.Format = read_formats[f];
        srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srv.Texture2D.MipLevels = 1;
        device->CreateShaderResourceView(depth[f], &srv, slot);
        slot.ptr += step;
    }
    D3D12_UNORDERED_ACCESS_VIEW_DESC uav = {};
    uav.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
    uav.Buffer.NumElements = kValues;
    uav.Buffer.StructureByteStride = 4;
    device->CreateUnorderedAccessView(output, nullptr, &uav, slot);

    ID3D12GraphicsCommandList* list = nullptr;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, nullptr,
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
    list->SetGraphicsRootSignature(root);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    for (UINT f = 0; f < 2; ++f) {
        list->ClearDepthStencilView(dsv[f], D3D12_CLEAR_FLAG_DEPTH, 0.0f, 0, 0, nullptr);
        list->OMSetRenderTargets(0, nullptr, FALSE, &dsv[f]);
        for (UINT i = 0; i < kCases; ++i) {
            const D3D12_VIEWPORT viewport = {
                64.0f * static_cast<float>(i), 0.0f, 64.0f, 64.0f, 0.0f, 1.0f};
            const D3D12_RECT scissor = {0, 0, 64 * static_cast<LONG>(kCases), 64};
            list->RSSetViewports(1, &viewport);
            list->RSSetScissorRects(1, &scissor);
            list->SetPipelineState(pipelines[f][i]);
            const float sides[2] = {cases[i].left, cases[i].right};
            list->SetGraphicsRoot32BitConstants(0, 2, sides, 0);
            list->DrawInstanced(4, 1, 0, 0);
        }
        transition(depth[f], D3D12_RESOURCE_STATE_DEPTH_WRITE,
                   D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }
    transition(output, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    list->SetComputeRootSignature(root);
    ID3D12DescriptorHeap* heaps[] = {heap};
    list->SetDescriptorHeaps(1, heaps);
    list->SetComputeRootDescriptorTable(1, heap->GetGPUDescriptorHandleForHeapStart());
    list->SetPipelineState(read_pipeline);
    list->Dispatch(1, 1, 1);
    transition(output, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    list->CopyBufferRegion(readback, 0, output, 0, UINT64{kValues} * 4);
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
    const bool clips_anyway = virtual_gpu();
    if (clips_anyway) {
        std::printf("depthbias: a virtual GPU cannot switch depth clipping off, not compared\n");
    }
    UINT wrong = 0;
    for (UINT i = 0; i < kValues; ++i) {
        const UINT f = i / kCases;
        const Case& c = cases[i % kCases];
        if (clips_anyway && c.clip == FALSE) {
            continue;
        }
        float v;
        std::memcpy(&v, bytes + size_t{i} * 4, 4);
        // The sloped quad's bias depends on how the rasterizer takes the slope; D16 holds 16 bits.
        const float slack = c.slope != 0.0f ? 0.0005f : f == 0 ? 0.00001f : 0.00004f;
        if (std::fabs(v - c.expected[f]) > slack) {
            std::printf("depthbias: %s, %s: %.6f, expected %.6f\n", f == 0 ? "D32" : "D16", c.name,
                        v, c.expected[f]);
            ++wrong;
        }
    }
    std::printf("depthbias: %u of %u values wrong\n", wrong, kValues);
    readback->Unmap(0, nullptr);

    ME_CloseHandle(fence_event);
    fence->Release();
    list->Release();
    heap->Release();
    dsv_heap->Release();
    readback->Release();
    output->Release();
    for (auto& texture : depth) {
        texture->Release();
    }
    for (auto& row : pipelines) {
        for (auto* pipeline : row) {
            pipeline->Release();
        }
    }
    read_pipeline->Release();
    root->Release();
    allocator->Release();
    queue->Release();
    device->Release();
    return wrong == 0 ? 0 : 1;
}
