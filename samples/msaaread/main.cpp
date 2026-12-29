// Draws a triangle into four-sample color and depth targets, then reads every sample of both in a
// compute shader (Texture2DMS). The samples have to agree with each other, with the depth that was
// written, and with what ResolveSubresource makes of the color target.
#include <d3d12.h>
#include <dxgi1_4.h>
#include <metal_engine.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#ifdef ME_DXBC
#include "msaaread_dxbc_shaders.h"
#else
#include "msaaread_shaders.h"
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
constexpr UINT64 kValues = UINT64{kSize} * kSize * 9;
constexpr UINT64 kOutputBytes = kValues * 4;
constexpr UINT kPitch = kSize * 4;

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

D3D12_RESOURCE_DESC texture_desc(DXGI_FORMAT format, UINT samples, D3D12_RESOURCE_FLAGS flags) {
    D3D12_RESOURCE_DESC d = {};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    d.Width = kSize;
    d.Height = kSize;
    d.DepthOrArraySize = 1;
    d.MipLevels = 1;
    d.Format = format;
    d.SampleDesc.Count = samples;
    d.Flags = flags;
    return d;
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

    D3D12_ROOT_SIGNATURE_DESC empty_desc = {};
    ID3DBlob* blob = nullptr;
    CHECK(D3D12SerializeRootSignature(&empty_desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, nullptr));
    ID3D12RootSignature* draw_root = nullptr;
    CHECK(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                      IID_PPV_ARGS(&draw_root)));
    blob->Release();
    D3D12_DESCRIPTOR_RANGE ranges[2] = {};
    ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    ranges[0].NumDescriptors = 3;
    ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    ranges[1].NumDescriptors = 1;
    ranges[1].OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;
    D3D12_ROOT_PARAMETER parameter = {};
    parameter.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameter.DescriptorTable = {2, ranges};
    parameter.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    D3D12_ROOT_SIGNATURE_DESC read_desc = {};
    read_desc.NumParameters = 1;
    read_desc.pParameters = &parameter;
    CHECK(D3D12SerializeRootSignature(&read_desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, nullptr));
    ID3D12RootSignature* read_root = nullptr;
    CHECK(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                      IID_PPV_ARGS(&read_root)));
    blob->Release();

    D3D12_GRAPHICS_PIPELINE_STATE_DESC draw_desc = {};
    draw_desc.pRootSignature = draw_root;
    draw_desc.VS = {kMsaaReadVS, kMsaaReadVSSize};
    draw_desc.PS = {kMsaaReadPS, kMsaaReadPSSize};
    draw_desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    draw_desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    draw_desc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    draw_desc.DepthStencilState.DepthEnable = TRUE;
    draw_desc.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
    draw_desc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
    draw_desc.SampleMask = UINT_MAX;
    draw_desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    draw_desc.NumRenderTargets = 1;
    draw_desc.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
    draw_desc.DSVFormat = DXGI_FORMAT_D32_FLOAT;
    draw_desc.SampleDesc.Count = 4;
    ID3D12PipelineState* draw_pipeline = nullptr;
    CHECK(device->CreateGraphicsPipelineState(&draw_desc, IID_PPV_ARGS(&draw_pipeline)));
    D3D12_COMPUTE_PIPELINE_STATE_DESC compute_desc = {};
    compute_desc.pRootSignature = read_root;
    compute_desc.CS = {kMsaaReadCS, kMsaaReadCSSize};
    ID3D12PipelineState* read_pipeline = nullptr;
    CHECK(device->CreateComputePipelineState(&compute_desc, IID_PPV_ARGS(&read_pipeline)));

    D3D12_HEAP_PROPERTIES default_heap = {};
    default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_HEAP_PROPERTIES readback_heap = {};
    readback_heap.Type = D3D12_HEAP_TYPE_READBACK;
    auto texture = [&](DXGI_FORMAT format, UINT samples, D3D12_RESOURCE_FLAGS flags,
                       ID3D12Resource** out) {
        const D3D12_RESOURCE_DESC d = texture_desc(format, samples, flags);
        return device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &d,
                                               D3D12_RESOURCE_STATE_COMMON, nullptr,
                                               IID_PPV_ARGS(out));
    };
    ID3D12Resource* color = nullptr;
    CHECK(texture(DXGI_FORMAT_R8G8B8A8_UNORM, 4, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, &color));
    ID3D12Resource* depth = nullptr;
    CHECK(texture(DXGI_FORMAT_D32_FLOAT, 4, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL, &depth));
    ID3D12Resource* single_depth = nullptr;
    CHECK(
        texture(DXGI_FORMAT_D32_FLOAT, 1, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL, &single_depth));
    ID3D12Resource* resolved = nullptr;
    CHECK(
        texture(DXGI_FORMAT_R8G8B8A8_UNORM, 1, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, &resolved));
    const D3D12_RESOURCE_DESC output_desc =
        buffer_desc(kOutputBytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    ID3D12Resource* output = nullptr;
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &output_desc,
                                          D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr,
                                          IID_PPV_ARGS(&output)));
    const D3D12_RESOURCE_DESC readback_desc =
        buffer_desc(kOutputBytes + UINT64{kPitch} * kSize, D3D12_RESOURCE_FLAG_NONE);
    ID3D12Resource* readback = nullptr;
    CHECK(device->CreateCommittedResource(&readback_heap, D3D12_HEAP_FLAG_NONE, &readback_desc,
                                          D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                          IID_PPV_ARGS(&readback)));

    D3D12_DESCRIPTOR_HEAP_DESC heap_desc = {};
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    heap_desc.NumDescriptors = 1;
    ID3D12DescriptorHeap* rtv_heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&rtv_heap)));
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
    heap_desc.NumDescriptors = 2;
    ID3D12DescriptorHeap* dsv_heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&dsv_heap)));
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heap_desc.NumDescriptors = 4;
    heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    ID3D12DescriptorHeap* heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&heap)));

    const D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtv_heap->GetCPUDescriptorHandleForHeapStart();
    device->CreateRenderTargetView(color, nullptr, rtv);
    const D3D12_CPU_DESCRIPTOR_HANDLE dsv = dsv_heap->GetCPUDescriptorHandleForHeapStart();
    device->CreateDepthStencilView(depth, nullptr, dsv);
    D3D12_CPU_DESCRIPTOR_HANDLE single_dsv = dsv;
    single_dsv.ptr += device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
    device->CreateDepthStencilView(single_depth, nullptr, single_dsv);

    const UINT step =
        device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    D3D12_CPU_DESCRIPTOR_HANDLE slot = heap->GetCPUDescriptorHandleForHeapStart();
    D3D12_SHADER_RESOURCE_VIEW_DESC srv = {};
    srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DMS;
    srv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    device->CreateShaderResourceView(color, &srv, slot);
    slot.ptr += step;
    srv.Format = DXGI_FORMAT_R32_FLOAT;
    device->CreateShaderResourceView(depth, &srv, slot);
    slot.ptr += step;
    srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srv.Texture2D.MipLevels = 1;
    device->CreateShaderResourceView(single_depth, &srv, slot);
    slot.ptr += step;
    D3D12_UNORDERED_ACCESS_VIEW_DESC uav = {};
    uav.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
    uav.Buffer.NumElements = static_cast<UINT>(kValues);
    uav.Buffer.StructureByteStride = 4;
    device->CreateUnorderedAccessView(output, nullptr, &uav, slot);

    ID3D12GraphicsCommandList* list = nullptr;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, draw_pipeline,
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
    transition(color, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_RENDER_TARGET);
    transition(depth, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_DEPTH_WRITE);
    transition(single_depth, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_DEPTH_WRITE);
    const float blue[4] = {0.0f, 0.0f, 1.0f, 1.0f};
    list->ClearRenderTargetView(rtv, blue, 0, nullptr);
    list->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
    list->ClearDepthStencilView(single_dsv, D3D12_CLEAR_FLAG_DEPTH, 0.75f, 0, 0, nullptr);
    const D3D12_VIEWPORT viewport = {0, 0, kSize, kSize, 0, 1};
    const D3D12_RECT scissor = {0, 0, kSize, kSize};
    list->RSSetViewports(1, &viewport);
    list->RSSetScissorRects(1, &scissor);
    list->SetGraphicsRootSignature(draw_root);
    list->OMSetRenderTargets(1, &rtv, FALSE, &dsv);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    list->DrawInstanced(3, 1, 0, 0);

    transition(color, D3D12_RESOURCE_STATE_RENDER_TARGET,
               D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    transition(depth, D3D12_RESOURCE_STATE_DEPTH_WRITE,
               D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    transition(single_depth, D3D12_RESOURCE_STATE_DEPTH_WRITE,
               D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    transition(resolved, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_RESOLVE_DEST);
    list->SetPipelineState(read_pipeline);
    list->SetComputeRootSignature(read_root);
    ID3D12DescriptorHeap* heaps[] = {heap};
    list->SetDescriptorHeaps(1, heaps);
    list->SetComputeRootDescriptorTable(0, heap->GetGPUDescriptorHandleForHeapStart());
    list->Dispatch(kSize / 8, kSize / 8, 1);

    transition(color, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
               D3D12_RESOURCE_STATE_RESOLVE_SOURCE);
    list->ResolveSubresource(resolved, 0, color, 0, DXGI_FORMAT_R8G8B8A8_UNORM);
    transition(resolved, D3D12_RESOURCE_STATE_RESOLVE_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
    transition(output, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    list->CopyBufferRegion(readback, 0, output, 0, kOutputBytes);
    D3D12_TEXTURE_COPY_LOCATION destination = {};
    destination.pResource = readback;
    destination.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    destination.PlacedFootprint.Offset = kOutputBytes;
    destination.PlacedFootprint.Footprint = {DXGI_FORMAT_R8G8B8A8_UNORM, kSize, kSize, 1, kPitch};
    D3D12_TEXTURE_COPY_LOCATION source = {};
    source.pResource = resolved;
    source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    list->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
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
    UINT wrong = 0;
    UINT covered = 0;
    UINT empty = 0;
    UINT partial = 0;
    for (UINT pixel = 0; pixel < kSize * kSize; ++pixel) {
        uint32_t values[9];
        std::memcpy(values, bytes + size_t{pixel} * sizeof values, sizeof values);
        int inside = 0;
        bool right = true;
        for (int s = 0; s < 4; ++s) {
            const bool red = values[s] == 0xFF0000FFU;
            right = right && (red || values[s] == 0xFFFF0000U);
            float z;
            std::memcpy(&z, &values[4 + s], 4);
            right = right && z == (red ? 0.25f : 1.0f);
            inside += red ? 1 : 0;
        }
        float single;
        std::memcpy(&single, &values[8], 4);
        right = right && single == 0.75f;
        const unsigned char* average = bytes + kOutputBytes + size_t{pixel} * 4;
        right = right && std::abs(average[0] - 255 * inside / 4) <= 1 &&
                std::abs(average[2] - 255 * (4 - inside) / 4) <= 1;
        wrong += right ? 0 : 1;
        covered += inside == 4 ? 1 : 0;
        empty += inside == 0 ? 1 : 0;
        partial += inside != 0 && inside != 4 ? 1 : 0;
    }
    readback->Unmap(0, nullptr);
    // Without pixels of all three kinds the checks above would prove little.
    const bool varied = covered > 0 && empty > 0 && partial > 0;
    std::printf("msaaread: %u of %u pixels wrong (%u covered, %u empty, %u partial)\n", wrong,
                kSize * kSize, covered, empty, partial);

    ME_CloseHandle(fence_event);
    fence->Release();
    list->Release();
    heap->Release();
    dsv_heap->Release();
    rtv_heap->Release();
    readback->Release();
    output->Release();
    resolved->Release();
    single_depth->Release();
    depth->Release();
    color->Release();
    read_pipeline->Release();
    draw_pipeline->Release();
    read_root->Release();
    draw_root->Release();
    allocator->Release();
    queue->Release();
    device->Release();
    return wrong == 0 && varied ? 0 : 1;
}
