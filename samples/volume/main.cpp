// One-dimensional and three-dimensional textures: an upload into a volume through a placed
// footprint, shader reads of a volume and a line, a shader write into a volume, a clear of a
// volume's unordered access view, a copy of a box between volumes, and a read back of every depth
// slice. Every value is checked on the CPU.
#include <d3d12.h>
#include <dxgi1_4.h>
#include <metal_engine.h>

#include <cstdint>
#include <cstdio>
#include <cstring>

#ifdef ME_DXBC
#include "volume_dxbc_shaders.h"
#else
#include "volume_shaders.h"
#endif

// Sizes and offsets here are small and known: widening a product is no risk.
// NOLINTBEGIN(bugprone-implicit-widening-of-multiplication-result)

#define CHECK(expr)                                                                                \
    do {                                                                                           \
        const HRESULT hr_ = (expr);                                                                \
        if (FAILED(hr_)) {                                                                         \
            std::fprintf(stderr, "%s failed: 0x%08x\n", #expr, (unsigned)hr_);                     \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)

namespace {

constexpr UINT kWidth = 8;
constexpr UINT kHeight = 4;
constexpr UINT kDepth = 4;
constexpr UINT kPitch = 256;              // D3D12 aligns a row of 8 texels to 256 bytes
constexpr UINT kSlice = kPitch * kHeight; // bytes from one depth slice to the next
constexpr UINT kOutWords = 150;
constexpr UINT kOutBytes = kOutWords * 4;
constexpr UINT kLutOffset = 8192; // after the volume and the line, at a multiple of 512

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

D3D12_RESOURCE_DESC volume_desc(UINT width, UINT height, UINT depth, D3D12_RESOURCE_FLAGS flags) {
    D3D12_RESOURCE_DESC d = {};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE3D;
    d.Width = width;
    d.Height = height;
    d.DepthOrArraySize = static_cast<UINT16>(depth);
    d.MipLevels = 1;
    d.Format = DXGI_FORMAT_R32_UINT;
    d.SampleDesc.Count = 1;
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

    D3D12_DESCRIPTOR_RANGE ranges[2] = {};
    ranges[0] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 3, 0, 0, 0};
    ranges[1] = {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 2, 0, 0, 3};
    D3D12_ROOT_PARAMETER parameter = {};
    parameter.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameter.DescriptorTable = {2, ranges};
    D3D12_ROOT_SIGNATURE_DESC root_desc = {};
    D3D12_STATIC_SAMPLER_DESC sampler = {};
    sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.MaxLOD = D3D12_FLOAT32_MAX;
    root_desc.NumParameters = 1;
    root_desc.pParameters = &parameter;
    root_desc.NumStaticSamplers = 1;
    root_desc.pStaticSamplers = &sampler;
    ID3DBlob* blob = nullptr;
    CHECK(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, nullptr));
    ID3D12RootSignature* root = nullptr;
    CHECK(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                      IID_PPV_ARGS(&root)));
    blob->Release();
    D3D12_COMPUTE_PIPELINE_STATE_DESC pso = {};
    pso.pRootSignature = root;
    pso.CS = {kVolumeCS, kVolumeCSSize};
    ID3D12PipelineState* pipeline = nullptr;
    CHECK(device->CreateComputePipelineState(&pso, IID_PPV_ARGS(&pipeline)));

    D3D12_HEAP_PROPERTIES default_heap = {};
    default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_HEAP_PROPERTIES upload_heap = {};
    upload_heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_HEAP_PROPERTIES readback_heap = {};
    readback_heap.Type = D3D12_HEAP_TYPE_READBACK;

    // The volume the shader reads, the one it writes, a small one for the clear and the copy, and a
    // line of 16 texels.
    const D3D12_RESOURCE_DESC read_desc =
        volume_desc(kWidth, kHeight, kDepth, D3D12_RESOURCE_FLAG_NONE);
    const D3D12_RESOURCE_DESC write_desc =
        volume_desc(kWidth, kHeight, kDepth, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    const D3D12_RESOURCE_DESC small_desc =
        volume_desc(4, 4, 4, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    D3D12_RESOURCE_DESC line_desc = {};
    line_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE1D;
    line_desc.Width = 16;
    line_desc.Height = 1;
    line_desc.DepthOrArraySize = 1;
    line_desc.MipLevels = 1;
    line_desc.Format = DXGI_FORMAT_R32_UINT;
    line_desc.SampleDesc.Count = 1;
    ID3D12Resource* volume = nullptr;
    ID3D12Resource* written = nullptr;
    ID3D12Resource* small_volume = nullptr;
    ID3D12Resource* line = nullptr;
    D3D12_RESOURCE_DESC lut_desc = volume_desc(2, 2, 2, D3D12_RESOURCE_FLAG_NONE);
    lut_desc.Format = DXGI_FORMAT_R32_FLOAT;
    ID3D12Resource* lut = nullptr;
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &lut_desc,
                                          D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                          IID_PPV_ARGS(&lut)));
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &read_desc,
                                          D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                          IID_PPV_ARGS(&volume)));
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &write_desc,
                                          D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr,
                                          IID_PPV_ARGS(&written)));
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &small_desc,
                                          D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr,
                                          IID_PPV_ARGS(&small_volume)));
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &line_desc,
                                          D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                          IID_PPV_ARGS(&line)));

    // The footprints the upload and the read backs use.
    UINT64 total = 0;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint = {};
    UINT rows = 0;
    UINT64 row_size = 0;
    device->GetCopyableFootprints(&read_desc, 0, 1, 0, &footprint, &rows, &row_size, &total);
    if (footprint.Footprint.Depth != kDepth || footprint.Footprint.RowPitch != kPitch ||
        total != UINT64{kSlice} * (kDepth - 1) + kPitch * (kHeight - 1) + kWidth * 4) {
        std::printf("volume: footprint is %u deep, pitch %u, %llu bytes\n",
                    footprint.Footprint.Depth, footprint.Footprint.RowPitch,
                    static_cast<unsigned long long>(total));
        return 1;
    }
    const UINT64 volume_bytes = UINT64{kSlice} * kDepth;

    const D3D12_RESOURCE_DESC upload_desc =
        buffer_desc(kLutOffset + 1024, D3D12_RESOURCE_FLAG_NONE);
    ID3D12Resource* upload = nullptr;
    CHECK(device->CreateCommittedResource(&upload_heap, D3D12_HEAP_FLAG_NONE, &upload_desc,
                                          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                          IID_PPV_ARGS(&upload)));
    unsigned char* mapped = nullptr;
    CHECK(upload->Map(0, nullptr, reinterpret_cast<void**>(&mapped)));
    std::memset(mapped, 0, kLutOffset + 1024);
    for (UINT z = 0; z < kDepth; ++z) {
        for (UINT y = 0; y < kHeight; ++y) {
            for (UINT x = 0; x < kWidth; ++x) {
                const uint32_t value = x + 10 * y + 100 * z;
                std::memcpy(mapped + z * kSlice + y * kPitch + x * 4, &value, 4);
            }
        }
    }
    // The line of 16 values lies after the volume.
    for (UINT x = 0; x < 16; ++x) {
        const uint32_t value = 500 + x;
        std::memcpy(mapped + volume_bytes + x * 4, &value, 4);
    }
    // The 2 x 2 x 2 volume the shader samples: x + 2y + 4z.
    for (UINT z = 0; z < 2; ++z) {
        for (UINT y = 0; y < 2; ++y) {
            for (UINT x = 0; x < 2; ++x) {
                const float value = static_cast<float>(x + 2 * y + 4 * z);
                std::memcpy(mapped + kLutOffset + z * 2 * kPitch + y * kPitch + x * 4, &value, 4);
            }
        }
    }
    upload->Unmap(0, nullptr);

    const D3D12_RESOURCE_DESC out_desc =
        buffer_desc(kOutBytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    ID3D12Resource* out = nullptr;
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &out_desc,
                                          D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr,
                                          IID_PPV_ARGS(&out)));
    const UINT64 written_offset = 0;
    const UINT64 small_offset = volume_bytes;
    const UINT64 target_offset = small_offset + UINT64{kPitch} * 4 * 4;
    const UINT64 out_offset = target_offset + UINT64{kPitch} * 4 * 4;
    // A volume drawn into one depth slice at a time, with an empty root signature and a triangle.
    D3D12_RESOURCE_DESC target_desc = volume_desc(4, 4, 4, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
    target_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    ID3D12Resource* target = nullptr;
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &target_desc,
                                          D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr,
                                          IID_PPV_ARGS(&target)));
    D3D12_ROOT_SIGNATURE_DESC empty_desc = {};
    ID3DBlob* empty_blob = nullptr;
    CHECK(D3D12SerializeRootSignature(&empty_desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &empty_blob,
                                      nullptr));
    ID3D12RootSignature* empty_root = nullptr;
    CHECK(device->CreateRootSignature(0, empty_blob->GetBufferPointer(),
                                      empty_blob->GetBufferSize(), IID_PPV_ARGS(&empty_root)));
    empty_blob->Release();
    D3D12_GRAPHICS_PIPELINE_STATE_DESC draw_desc = {};
    draw_desc.pRootSignature = empty_root;
    draw_desc.VS = {kVolumeVS, kVolumeVSSize};
    draw_desc.PS = {kVolumePS, kVolumePSSize};
    draw_desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    draw_desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    draw_desc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    draw_desc.SampleMask = UINT_MAX;
    draw_desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    draw_desc.NumRenderTargets = 1;
    draw_desc.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
    draw_desc.SampleDesc.Count = 1;
    ID3D12PipelineState* draw_pipeline = nullptr;
    CHECK(device->CreateGraphicsPipelineState(&draw_desc, IID_PPV_ARGS(&draw_pipeline)));
    D3D12_DESCRIPTOR_HEAP_DESC rtv_heap_desc = {};
    rtv_heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    rtv_heap_desc.NumDescriptors = 3;
    ID3D12DescriptorHeap* rtv_heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&rtv_heap_desc, IID_PPV_ARGS(&rtv_heap)));
    const UINT rtv_step = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtv_heap->GetCPUDescriptorHandleForHeapStart();
    D3D12_RENDER_TARGET_VIEW_DESC rtv_desc = {};
    rtv_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    rtv_desc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE3D;
    rtv_desc.Texture3D = {0, 0, 4}; // all four slices
    device->CreateRenderTargetView(target, &rtv_desc, rtv);
    rtv.ptr += rtv_step;
    rtv_desc.Texture3D = {0, 2, 1}; // slice 2
    device->CreateRenderTargetView(target, &rtv_desc, rtv);
    rtv.ptr += rtv_step;
    rtv_desc.Texture3D = {0, 1, 1}; // slice 1
    device->CreateRenderTargetView(target, &rtv_desc, rtv);
    const D3D12_RESOURCE_DESC readback_desc =
        buffer_desc(out_offset + kOutBytes, D3D12_RESOURCE_FLAG_NONE);
    ID3D12Resource* readback = nullptr;
    CHECK(device->CreateCommittedResource(&readback_heap, D3D12_HEAP_FLAG_NONE, &readback_desc,
                                          D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                          IID_PPV_ARGS(&readback)));

    D3D12_DESCRIPTOR_HEAP_DESC heap_desc = {};
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heap_desc.NumDescriptors = 6;
    heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    ID3D12DescriptorHeap* heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&heap)));
    heap_desc.NumDescriptors = 1;
    heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
    ID3D12DescriptorHeap* cpu_heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&cpu_heap)));
    const UINT step =
        device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    D3D12_CPU_DESCRIPTOR_HANDLE view = heap->GetCPUDescriptorHandleForHeapStart();
    D3D12_SHADER_RESOURCE_VIEW_DESC srv = {};
    srv.Format = DXGI_FORMAT_R32_UINT;
    srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
    srv.Texture3D.MipLevels = 1;
    device->CreateShaderResourceView(volume, &srv, view);
    view.ptr += step;
    srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE1D;
    srv.Texture1D.MipLevels = 1;
    device->CreateShaderResourceView(line, &srv, view);
    view.ptr += step;
    srv.Format = DXGI_FORMAT_R32_FLOAT;
    srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
    srv.Texture3D.MipLevels = 1;
    device->CreateShaderResourceView(lut, &srv, view);
    view.ptr += step;
    D3D12_UNORDERED_ACCESS_VIEW_DESC uav = {};
    uav.Format = DXGI_FORMAT_R32_UINT;
    uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE3D;
    uav.Texture3D.WSize = kDepth;
    device->CreateUnorderedAccessView(written, nullptr, &uav, view);
    view.ptr += step;
    D3D12_UNORDERED_ACCESS_VIEW_DESC buffer_uav = {};
    buffer_uav.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
    buffer_uav.Buffer.NumElements = kOutWords;
    buffer_uav.Buffer.StructureByteStride = 4;
    device->CreateUnorderedAccessView(out, nullptr, &buffer_uav, view);
    view.ptr += step;
    // The view the clear uses, once in the shader-visible heap and once in the other one.
    uav.Texture3D.WSize = 4;
    device->CreateUnorderedAccessView(small_volume, nullptr, &uav, view);
    device->CreateUnorderedAccessView(small_volume, nullptr, &uav,
                                      cpu_heap->GetCPUDescriptorHandleForHeapStart());
    D3D12_GPU_DESCRIPTOR_HANDLE clear_gpu = heap->GetGPUDescriptorHandleForHeapStart();
    clear_gpu.ptr += 5 * step;

    ID3D12GraphicsCommandList* list = nullptr;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, pipeline,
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

    // Upload the volume (all of it, then the line).
    D3D12_TEXTURE_COPY_LOCATION destination = {};
    destination.pResource = volume;
    destination.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    D3D12_TEXTURE_COPY_LOCATION source = {};
    source.pResource = upload;
    source.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    source.PlacedFootprint.Footprint = {DXGI_FORMAT_R32_UINT, kWidth, kHeight, kDepth, kPitch};
    list->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
    destination.pResource = line;
    source.PlacedFootprint.Offset = volume_bytes;
    source.PlacedFootprint.Footprint = {DXGI_FORMAT_R32_UINT, 16, 1, 1, kPitch};
    list->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
    source.PlacedFootprint.Offset = kLutOffset;
    source.PlacedFootprint.Footprint = {DXGI_FORMAT_R32_FLOAT, 2, 2, 2, kPitch};
    destination.pResource = lut;
    list->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
    transition(lut, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    transition(volume, D3D12_RESOURCE_STATE_COPY_DEST,
               D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    transition(line, D3D12_RESOURCE_STATE_COPY_DEST,
               D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

    list->SetComputeRootSignature(root);
    ID3D12DescriptorHeap* heaps[] = {heap};
    list->SetDescriptorHeaps(1, heaps);
    list->SetComputeRootDescriptorTable(0, heap->GetGPUDescriptorHandleForHeapStart());
    list->Dispatch(1, 1, 1);

    // Clear the small volume, then copy a 4 x 2 x 2 box of the first volume into it at (0, 1, 1).
    const UINT clear_value[4] = {7, 7, 7, 7};
    list->ClearUnorderedAccessViewUint(clear_gpu, cpu_heap->GetCPUDescriptorHandleForHeapStart(),
                                       small_volume, clear_value, 0, nullptr);
    transition(volume, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
               D3D12_RESOURCE_STATE_COPY_SOURCE);
    transition(small_volume, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_DEST);
    D3D12_TEXTURE_COPY_LOCATION copy_to = {};
    copy_to.pResource = small_volume;
    copy_to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    D3D12_TEXTURE_COPY_LOCATION copy_from = copy_to;
    copy_from.pResource = volume;
    const D3D12_BOX box = {2, 1, 1, 6, 3, 3};
    list->CopyTextureRegion(&copy_to, 0, 1, 1, &copy_from, &box);

    // Slice 0 to 3 blue, then a red triangle over slice 2 and a green clear of slice 1.
    {
        D3D12_CPU_DESCRIPTOR_HANDLE view_all = rtv_heap->GetCPUDescriptorHandleForHeapStart();
        D3D12_CPU_DESCRIPTOR_HANDLE view_two = view_all;
        view_two.ptr += rtv_step;
        D3D12_CPU_DESCRIPTOR_HANDLE view_one = view_two;
        view_one.ptr += rtv_step;
        const float blue[4] = {0.0f, 0.0f, 1.0f, 1.0f};
        const float green[4] = {0.0f, 1.0f, 0.0f, 1.0f};
        list->ClearRenderTargetView(view_all, blue, 0, nullptr);
        list->SetGraphicsRootSignature(empty_root);
        list->SetPipelineState(draw_pipeline);
        list->OMSetRenderTargets(1, &view_two, FALSE, nullptr);
        const D3D12_VIEWPORT viewport = {0, 0, 4, 4, 0, 1};
        const D3D12_RECT scissor = {0, 0, 4, 4};
        list->RSSetViewports(1, &viewport);
        list->RSSetScissorRects(1, &scissor);
        list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        list->DrawInstanced(3, 1, 0, 0);
        list->ClearRenderTargetView(view_one, green, 0, nullptr);
        transition(target, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
    }
    // Read everything back.
    transition(written, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    transition(small_volume, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
    transition(out, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    D3D12_TEXTURE_COPY_LOCATION back = {};
    back.pResource = readback;
    back.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    D3D12_TEXTURE_COPY_LOCATION whole = {};
    whole.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    whole.pResource = written;
    back.PlacedFootprint.Offset = written_offset;
    back.PlacedFootprint.Footprint = {DXGI_FORMAT_R32_UINT, kWidth, kHeight, kDepth, kPitch};
    list->CopyTextureRegion(&back, 0, 0, 0, &whole, nullptr);
    whole.pResource = small_volume;
    back.PlacedFootprint.Offset = small_offset;
    back.PlacedFootprint.Footprint = {DXGI_FORMAT_R32_UINT, 4, 4, 4, kPitch};
    list->CopyTextureRegion(&back, 0, 0, 0, &whole, nullptr);
    whole.pResource = target;
    back.PlacedFootprint.Offset = target_offset;
    back.PlacedFootprint.Footprint = {DXGI_FORMAT_R8G8B8A8_UNORM, 4, 4, 4, kPitch};
    list->CopyTextureRegion(&back, 0, 0, 0, &whole, nullptr);
    list->CopyBufferRegion(readback, out_offset, out, 0, kOutBytes);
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
    auto word = [&](UINT64 offset) {
        uint32_t v;
        std::memcpy(&v, bytes + offset, 4);
        return v;
    };
    UINT wrong = 0;
    // What the shader wrote into the second volume.
    for (UINT z = 0; z < kDepth; ++z) {
        for (UINT y = 0; y < kHeight; ++y) {
            for (UINT x = 0; x < kWidth; ++x) {
                const uint32_t expected = 1000 + x + 8 * (y + 4 * z);
                const uint32_t got = word(written_offset + z * kSlice + y * kPitch + x * 4);
                if (got != expected && wrong++ < 8) {
                    std::printf("volume: written (%u,%u,%u) is %u, expected %u\n", x, y, z, got,
                                expected);
                }
            }
        }
    }
    // The small volume: the clear value, but for the copied box.
    for (UINT z = 0; z < 4; ++z) {
        for (UINT y = 0; y < 4; ++y) {
            for (UINT x = 0; x < 4; ++x) {
                const bool inside = y >= 1 && y < 3 && z >= 1 && z < 3;
                const uint32_t expected =
                    inside ? (x + 2) + 10 * (y - 1 + 1) + 100 * (z - 1 + 1) : 7;
                const uint32_t got = word(small_offset + z * (kPitch * 4) + y * kPitch + x * 4);
                if (got != expected && wrong++ < 16) {
                    std::printf("volume: small (%u,%u,%u) is %u, expected %u\n", x, y, z, got,
                                expected);
                }
            }
        }
    }
    // What the shader read: the volume, the line and the volume's size.
    for (UINT i = 0; i < kWidth * kHeight * kDepth; ++i) {
        const UINT x = i % 8;
        const UINT y = i / 8 % 4;
        const UINT z = i / 32;
        const uint32_t expected = x + 10 * y + 100 * z;
        if (word(out_offset + i * 4) != expected && wrong++ < 24) {
            std::printf("volume: read %u is %u, expected %u\n", i, word(out_offset + i * 4),
                        expected);
        }
    }
    for (UINT i = 0; i < 16; ++i) {
        if (word(out_offset + (128 + i) * 4) != 500 + i && wrong++ < 32) {
            std::printf("volume: line %u is %u, expected %u\n", i, word(out_offset + (128 + i) * 4),
                        500 + i);
        }
    }
    const uint32_t size[3] = {word(out_offset + 144 * 4), word(out_offset + 145 * 4),
                              word(out_offset + 146 * 4)};
    if (size[0] != kWidth || size[1] != kHeight || size[2] != kDepth) {
        std::printf("volume: size is %u x %u x %u\n", size[0], size[1], size[2]);
        ++wrong;
    }
    const float sampled[3] = {*reinterpret_cast<const float*>(bytes + out_offset + 147 * 4),
                              *reinterpret_cast<const float*>(bytes + out_offset + 148 * 4),
                              *reinterpret_cast<const float*>(bytes + out_offset + 149 * 4)};
    // Point (0.75, 0.25, 0.75) lies on the center of the texel at x = 1, y = 0, z = 1.
    const float want[3] = {3.5f, 0.0f, 5.0f};
    for (int i = 0; i < 3; ++i) {
        if (sampled[i] < want[i] - 0.01f || sampled[i] > want[i] + 0.01f) {
            std::printf("volume: sample %d is %f, expected %f\n", i, sampled[i], want[i]);
            ++wrong;
        }
    }
    // Slices 0 and 3 are blue, slice 1 green and slice 2 red.
    const unsigned char want_color[4][3] = {{0, 0, 255}, {0, 255, 0}, {255, 0, 0}, {0, 0, 255}};
    for (UINT z = 0; z < 4; ++z) {
        for (UINT y = 0; y < 4; ++y) {
            for (UINT x = 0; x < 4; ++x) {
                const unsigned char* p =
                    bytes + target_offset + z * (kPitch * 4) + y * kPitch + x * 4;
                if ((p[0] != want_color[z][0] || p[1] != want_color[z][1] ||
                     p[2] != want_color[z][2] || p[3] != 255) &&
                    wrong++ < 40) {
                    std::printf("volume: target (%u,%u,%u) is %u,%u,%u,%u\n", x, y, z, p[0], p[1],
                                p[2], p[3]);
                }
            }
        }
    }
    std::printf("volume: %u values wrong\n", wrong);
    readback->Unmap(0, nullptr);

    ME_CloseHandle(fence_event);
    fence->Release();
    list->Release();
    cpu_heap->Release();
    heap->Release();
    readback->Release();
    out->Release();
    upload->Release();
    rtv_heap->Release();
    draw_pipeline->Release();
    empty_root->Release();
    target->Release();
    line->Release();
    lut->Release();
    small_volume->Release();
    written->Release();
    volume->Release();
    pipeline->Release();
    root->Release();
    allocator->Release();
    queue->Release();
    device->Release();
    return wrong == 0 ? 0 : 1;
}
// NOLINTEND(bugprone-implicit-widening-of-multiplication-result)
