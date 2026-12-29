// Shader model 6.6 descriptor heap indexing: a shader picks two textures, two buffers and a sampler
// out of the descriptor heaps by index, the indices coming from root constants.
#include <d3d12.h>
#include <dxgi1_4.h>
#include <metal_engine.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "bindless_shaders.h"

#define CHECK(expr)                                                                                \
    do {                                                                                           \
        const HRESULT hr_ = (expr);                                                                \
        if (FAILED(hr_)) {                                                                         \
            std::fprintf(stderr, "%s failed: 0x%08x\n", #expr, (unsigned)hr_);                     \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)

namespace {

constexpr UINT kValues = 14;
constexpr UINT kBytes = kValues * 4;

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

#ifdef ME_NATIVE_D3D12
// On Windows a GPU without shader model 6.6 gives way to the software rasterizer, which has it, so
// that there is something to compare the Mac's values with.
void use_warp_without_shader_model_66(ID3D12Device*& device) {
    D3D12_FEATURE_DATA_SHADER_MODEL model = {D3D_SHADER_MODEL_6_6};
    if (SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &model, sizeof(model))) &&
        model.HighestShaderModel >= D3D_SHADER_MODEL_6_6) {
        return;
    }
    IDXGIFactory4* factory = nullptr;
    IDXGIAdapter* warp = nullptr;
    ID3D12Device* software = nullptr;
    if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) &&
        SUCCEEDED(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp))) &&
        SUCCEEDED(D3D12CreateDevice(warp, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&software)))) {
        std::printf("bindless: the GPU has no shader model 6.6, using the software rasterizer\n");
        device->Release();
        device = software;
    }
    if (warp != nullptr) {
        warp->Release();
    }
    if (factory != nullptr) {
        factory->Release();
    }
}
#endif

} // namespace

int main() {
    ME_SetLogCallback(print_diagnostic);
    ID3D12Device* device = nullptr;
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)));
#ifdef ME_NATIVE_D3D12
    use_warp_without_shader_model_66(device);
#endif
    D3D12_FEATURE_DATA_SHADER_MODEL model = {D3D_SHADER_MODEL_6_6};
    if (FAILED(device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &model, sizeof(model))) ||
        model.HighestShaderModel < D3D_SHADER_MODEL_6_6) {
        std::printf("bindless: this device reports no shader model 6.6, nothing to compare\n");
        return 0;
    }
    D3D12_COMMAND_QUEUE_DESC queue_desc = {};
    ID3D12CommandQueue* queue = nullptr;
    CHECK(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)));
    ID3D12CommandAllocator* allocator = nullptr;
    CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)));

    D3D12_ROOT_PARAMETER parameter = {};
    parameter.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameter.Constants = {0, 0, 14};
    D3D12_ROOT_SIGNATURE_DESC root_desc = {};
    root_desc.NumParameters = 1;
    root_desc.pParameters = &parameter;
    // Two flags together are valid; the analyzer only accepts single enumerators.
    // NOLINTBEGIN(clang-analyzer-optin.core.EnumCastOutOfRange)
    root_desc.Flags = static_cast<D3D12_ROOT_SIGNATURE_FLAGS>(
        int{D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED} |
        int{D3D12_ROOT_SIGNATURE_FLAG_SAMPLER_HEAP_DIRECTLY_INDEXED});
    // NOLINTEND(clang-analyzer-optin.core.EnumCastOutOfRange)
    ID3DBlob* blob = nullptr;
    CHECK(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, nullptr));
    ID3D12RootSignature* root = nullptr;
    CHECK(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                      IID_PPV_ARGS(&root)));
    blob->Release();
    D3D12_COMPUTE_PIPELINE_STATE_DESC pso = {};
    pso.pRootSignature = root;
    pso.CS = {kBindlessCS, kBindlessCSSize};
    ID3D12PipelineState* pipeline = nullptr;
    CHECK(device->CreateComputePipelineState(&pso, IID_PPV_ARGS(&pipeline)));

    D3D12_HEAP_PROPERTIES default_heap = {};
    default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_HEAP_PROPERTIES upload_heap = {};
    upload_heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_HEAP_PROPERTIES readback_heap = {};
    readback_heap.Type = D3D12_HEAP_TYPE_READBACK;

    D3D12_RESOURCE_DESC texture_desc = {};
    texture_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    texture_desc.Width = 4;
    texture_desc.Height = 4;
    texture_desc.DepthOrArraySize = 1;
    texture_desc.MipLevels = 1;
    texture_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    texture_desc.SampleDesc.Count = 1;
    texture_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    ID3D12Resource* textures[2] = {};
    for (auto& texture : textures) {
        CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &texture_desc,
                                              D3D12_RESOURCE_STATE_COMMON, nullptr,
                                              IID_PPV_ARGS(&texture)));
    }
    const D3D12_RESOURCE_DESC source_desc = buffer_desc(64, D3D12_RESOURCE_FLAG_NONE);
    ID3D12Resource* source = nullptr;
    CHECK(device->CreateCommittedResource(&upload_heap, D3D12_HEAP_FLAG_NONE, &source_desc,
                                          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                          IID_PPV_ARGS(&source)));
    void* mapped = nullptr;
    CHECK(source->Map(0, nullptr, &mapped));
    const float numbers[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    std::memcpy(mapped, numbers, sizeof(numbers));
    source->Unmap(0, nullptr);
    const D3D12_RESOURCE_DESC output_desc =
        buffer_desc(kBytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    ID3D12Resource* output = nullptr;
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &output_desc,
                                          D3D12_RESOURCE_STATE_COMMON, nullptr,
                                          IID_PPV_ARGS(&output)));
    const D3D12_RESOURCE_DESC readback_desc = buffer_desc(kBytes, D3D12_RESOURCE_FLAG_NONE);
    ID3D12Resource* readback = nullptr;
    CHECK(device->CreateCommittedResource(&readback_heap, D3D12_HEAP_FLAG_NONE, &readback_desc,
                                          D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                          IID_PPV_ARGS(&readback)));

    // What the first pass writes: a buffer read as floats and a texture of one float a texel.
    ID3D12Resource* written_buffer = nullptr;
    const D3D12_RESOURCE_DESC written_desc =
        buffer_desc(256, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &written_desc,
                                          D3D12_RESOURCE_STATE_COMMON, nullptr,
                                          IID_PPV_ARGS(&written_buffer)));
    D3D12_RESOURCE_DESC float_desc = texture_desc;
    float_desc.Format = DXGI_FORMAT_R32_FLOAT;
    float_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    ID3D12Resource* written_texture = nullptr;
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &float_desc,
                                          D3D12_RESOURCE_STATE_COMMON, nullptr,
                                          IID_PPV_ARGS(&written_texture)));

    D3D12_RESOURCE_DESC array_desc = float_desc;
    array_desc.DepthOrArraySize = 2;
    ID3D12Resource* written_array = nullptr;
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &array_desc,
                                          D3D12_RESOURCE_STATE_COMMON, nullptr,
                                          IID_PPV_ARGS(&written_array)));

    ID3D12Resource* scale = nullptr;
    const D3D12_RESOURCE_DESC scale_desc = buffer_desc(256, D3D12_RESOURCE_FLAG_NONE);
    CHECK(device->CreateCommittedResource(&upload_heap, D3D12_HEAP_FLAG_NONE, &scale_desc,
                                          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                          IID_PPV_ARGS(&scale)));
    CHECK(scale->Map(0, nullptr, &mapped));
    const float scales[4] = {21.0f, 22.0f, 23.0f, 24.0f};
    std::memcpy(mapped, scales, sizeof(scales));
    scale->Unmap(0, nullptr);

    // A line of four floats and a volume of two by two by two, filled by copies from a buffer.
    D3D12_RESOURCE_DESC line_desc = texture_desc;
    line_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE1D;
    line_desc.Width = 4;
    line_desc.Height = 1;
    line_desc.Format = DXGI_FORMAT_R32_FLOAT;
    line_desc.Flags = D3D12_RESOURCE_FLAG_NONE;
    D3D12_RESOURCE_DESC volume_desc = line_desc;
    volume_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE3D;
    volume_desc.Width = 2;
    volume_desc.Height = 2;
    volume_desc.DepthOrArraySize = 2;
    ID3D12Resource* line_texture = nullptr;
    ID3D12Resource* volume_texture = nullptr;
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &line_desc,
                                          D3D12_RESOURCE_STATE_COMMON, nullptr,
                                          IID_PPV_ARGS(&line_texture)));
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &volume_desc,
                                          D3D12_RESOURCE_STATE_COMMON, nullptr,
                                          IID_PPV_ARGS(&volume_texture)));
    const D3D12_RESOURCE_DESC texels_desc = buffer_desc(4096, D3D12_RESOURCE_FLAG_NONE);
    ID3D12Resource* texels = nullptr;
    CHECK(device->CreateCommittedResource(&upload_heap, D3D12_HEAP_FLAG_NONE, &texels_desc,
                                          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                          IID_PPV_ARGS(&texels)));
    CHECK(texels->Map(0, nullptr, &mapped));
    std::memset(mapped, 0, 4096);
    const float line_values[4] = {10.0f, 20.0f, 30.0f, 40.0f};
    std::memcpy(mapped, line_values, sizeof(line_values)); // row pitch of 256 at offset 0
    for (UINT z = 0; z < 2; ++z) {
        for (UINT y = 0; y < 2; ++y) {
            for (UINT x = 0; x < 2; ++x) {
                const float value = static_cast<float>(1 + x + 2 * y + 4 * z);
                std::memcpy(static_cast<char*>(mapped) + 1024 + size_t{z} * 512 + size_t{y} * 256 +
                                size_t{x} * 4,
                            &value, 4);
            }
        }
    }
    texels->Unmap(0, nullptr);

    // The heap: the slots are used in no order the shader could guess.
    constexpr UINT kOutputSlot = 1;
    constexpr UINT kTextureSlot = 3;
    constexpr UINT kBufferSlot = 5;
    constexpr UINT kOtherTextureSlot = 6;
    constexpr UINT kSamplerSlot = 2;
    constexpr UINT kFloatViewSlot = 0;
    constexpr UINT kUintViewSlot = 9;
    constexpr UINT kWrittenBufferSlot = 4;
    constexpr UINT kWrittenTextureSlot = 8;
    constexpr UINT kConstantSlot = 10;
    constexpr UINT kWrittenArraySlot = 11;
    constexpr UINT kLineSlot = 12;
    constexpr UINT kVolumeSlot = 13;
    D3D12_DESCRIPTOR_HEAP_DESC heap_desc = {};
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heap_desc.NumDescriptors = 14;
    heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    ID3D12DescriptorHeap* heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&heap)));
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER;
    heap_desc.NumDescriptors = 4;
    ID3D12DescriptorHeap* sampler_heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&sampler_heap)));
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    heap_desc.NumDescriptors = 2;
    heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
    ID3D12DescriptorHeap* rtv_heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&rtv_heap)));

    const UINT step =
        device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    auto view_at = [&](UINT slot) {
        D3D12_CPU_DESCRIPTOR_HANDLE h = heap->GetCPUDescriptorHandleForHeapStart();
        h.ptr += SIZE_T{slot} * step;
        return h;
    };
    for (UINT i = 0; i < 2; ++i) {
        D3D12_SHADER_RESOURCE_VIEW_DESC srv = {};
        srv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srv.Texture2D.MipLevels = 1;
        device->CreateShaderResourceView(textures[i], &srv,
                                         view_at(i == 0 ? kTextureSlot : kOtherTextureSlot));
    }
    D3D12_SHADER_RESOURCE_VIEW_DESC line_srv = {};
    line_srv.Format = DXGI_FORMAT_R32_FLOAT;
    line_srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE1D;
    line_srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    line_srv.Texture1D.MipLevels = 1;
    device->CreateShaderResourceView(line_texture, &line_srv, view_at(kLineSlot));
    D3D12_SHADER_RESOURCE_VIEW_DESC volume_srv = line_srv;
    volume_srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
    volume_srv.Texture3D.MipLevels = 1;
    device->CreateShaderResourceView(volume_texture, &volume_srv, view_at(kVolumeSlot));
    D3D12_SHADER_RESOURCE_VIEW_DESC buffer_srv = {};
    buffer_srv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    buffer_srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    buffer_srv.Buffer.NumElements = 16;
    buffer_srv.Buffer.StructureByteStride = 4;
    device->CreateShaderResourceView(source, &buffer_srv, view_at(kBufferSlot));
    D3D12_UNORDERED_ACCESS_VIEW_DESC uav = {};
    uav.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
    uav.Buffer.NumElements = kValues;
    uav.Buffer.StructureByteStride = 4;
    device->CreateUnorderedAccessView(output, nullptr, &uav, view_at(kOutputSlot));
    D3D12_SHADER_RESOURCE_VIEW_DESC typed_srv = buffer_srv;
    typed_srv.Buffer.StructureByteStride = 0;
    typed_srv.Format = DXGI_FORMAT_R32_FLOAT;
    device->CreateShaderResourceView(source, &typed_srv, view_at(kFloatViewSlot));
    typed_srv.Format = DXGI_FORMAT_R32_UINT;
    device->CreateShaderResourceView(source, &typed_srv, view_at(kUintViewSlot));
    D3D12_UNORDERED_ACCESS_VIEW_DESC typed_uav = {};
    typed_uav.Format = DXGI_FORMAT_R32_FLOAT;
    typed_uav.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
    typed_uav.Buffer.NumElements = 64;
    device->CreateUnorderedAccessView(written_buffer, nullptr, &typed_uav,
                                      view_at(kWrittenBufferSlot));
    D3D12_UNORDERED_ACCESS_VIEW_DESC texture_uav = {};
    texture_uav.Format = DXGI_FORMAT_R32_FLOAT;
    texture_uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    device->CreateUnorderedAccessView(written_texture, nullptr, &texture_uav,
                                      view_at(kWrittenTextureSlot));
    D3D12_UNORDERED_ACCESS_VIEW_DESC array_uav = {};
    array_uav.Format = DXGI_FORMAT_R32_FLOAT;
    array_uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2DARRAY;
    array_uav.Texture2DArray.ArraySize = 2;
    device->CreateUnorderedAccessView(written_array, nullptr, &array_uav,
                                      view_at(kWrittenArraySlot));
    const D3D12_CONSTANT_BUFFER_VIEW_DESC constant_view = {scale->GetGPUVirtualAddress(), 256};
    device->CreateConstantBufferView(&constant_view, view_at(kConstantSlot));
    D3D12_SAMPLER_DESC sampler = {};
    sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.MaxLOD = D3D12_FLOAT32_MAX;
    D3D12_CPU_DESCRIPTOR_HANDLE sampler_at = sampler_heap->GetCPUDescriptorHandleForHeapStart();
    sampler_at.ptr += SIZE_T{kSamplerSlot} *
                      device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
    device->CreateSampler(&sampler, sampler_at);
    D3D12_CPU_DESCRIPTOR_HANDLE rtv[2] = {rtv_heap->GetCPUDescriptorHandleForHeapStart(), {}};
    rtv[1].ptr =
        rtv[0].ptr + device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    device->CreateRenderTargetView(textures[0], nullptr, rtv[0]);
    device->CreateRenderTargetView(textures[1], nullptr, rtv[1]);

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
    transition(textures[0], D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_RENDER_TARGET);
    transition(textures[1], D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_RENDER_TARGET);
    transition(output, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    const float first[4] = {0.25f, 0.5f, 0.75f, 1.0f};
    const float second[4] = {0.1f, 0.2f, 0.9f, 1.0f};
    list->ClearRenderTargetView(rtv[0], first, 0, nullptr);
    list->ClearRenderTargetView(rtv[1], second, 0, nullptr);
    transition(textures[0], D3D12_RESOURCE_STATE_RENDER_TARGET,
               D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    transition(textures[1], D3D12_RESOURCE_STATE_RENDER_TARGET,
               D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    // The line and the volume are copied in and read as shader resources.
    transition(line_texture, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    transition(volume_texture, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    D3D12_TEXTURE_COPY_LOCATION copy_to = {};
    copy_to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    D3D12_TEXTURE_COPY_LOCATION copy_from = {};
    copy_from.pResource = texels;
    copy_from.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    copy_to.pResource = line_texture;
    copy_from.PlacedFootprint.Offset = 0;
    copy_from.PlacedFootprint.Footprint = {DXGI_FORMAT_R32_FLOAT, 4, 1, 1, 256};
    list->CopyTextureRegion(&copy_to, 0, 0, 0, &copy_from, nullptr);
    copy_to.pResource = volume_texture;
    copy_from.PlacedFootprint.Offset = 1024;
    copy_from.PlacedFootprint.Footprint = {DXGI_FORMAT_R32_FLOAT, 2, 2, 2, 256};
    list->CopyTextureRegion(&copy_to, 0, 0, 0, &copy_from, nullptr);
    transition(line_texture, D3D12_RESOURCE_STATE_COPY_DEST,
               D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    transition(volume_texture, D3D12_RESOURCE_STATE_COPY_DEST,
               D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    list->SetComputeRootSignature(root);
    ID3D12DescriptorHeap* heaps[] = {heap, sampler_heap};
    list->SetDescriptorHeaps(2, heaps);
    transition(written_buffer, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    transition(written_texture, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    transition(written_array, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    UINT constants[14] = {
        kTextureSlot,   kOtherTextureSlot, kBufferSlot,        kOutputSlot,         kSamplerSlot,
        kFloatViewSlot, kUintViewSlot,     kWrittenBufferSlot, kWrittenTextureSlot, 0,
        kConstantSlot,  kWrittenArraySlot, kLineSlot,          kVolumeSlot};
    list->SetComputeRoot32BitConstants(0, 14, constants, 0);
    list->Dispatch(1, 1, 1);
    D3D12_RESOURCE_BARRIER written = {};
    written.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    list->ResourceBarrier(1, &written);
    // The second pass runs from a bundle, which indexes the heaps of the list that calls it.
    constants[9] = 1;
    ID3D12CommandAllocator* bundle_allocator = nullptr;
    CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_BUNDLE,
                                         IID_PPV_ARGS(&bundle_allocator)));
    ID3D12GraphicsCommandList* bundle = nullptr;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_BUNDLE, bundle_allocator, pipeline,
                                    IID_PPV_ARGS(&bundle)));
    bundle->SetDescriptorHeaps(2, heaps);
    bundle->SetComputeRootSignature(root);
    bundle->SetComputeRoot32BitConstants(0, 14, constants, 0);
    bundle->Dispatch(1, 1, 1);
    CHECK(bundle->Close());
    list->ExecuteBundle(bundle);
    transition(output, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    list->CopyBufferRegion(readback, 0, output, 0, kBytes);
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
    // Eight bits hold 0.25, 0.5 and 0.9 as 64, 128 and 230 over 255; the buffer holds plain
    // numbers.
    const float expected[kValues] = {64.0f / 255.0f,
                                     128.0f / 255.0f,
                                     230.0f / 255.0f,
                                     64.0f / 255.0f,
                                     5.0f,
                                     static_cast<float>(kBufferSlot),
                                     3.0f,
                                     7.5f,
                                     8.5f,
                                     4.0f,
                                     22.0f,
                                     9.5f,
                                     30.0f,
                                     8.0f};
    UINT wrong = 0;
    for (UINT i = 0; i < kValues; ++i) {
        float v;
        std::memcpy(&v, bytes + size_t{i} * 4, 4);
        if (std::fabs(v - expected[i]) > 0.01f) {
            std::printf("bindless: value %u is %f, expected %f\n", i, v, expected[i]);
            ++wrong;
        }
    }
    std::printf("bindless: %u of %u values wrong\n", wrong, kValues);
    readback->Unmap(0, nullptr);

    ME_CloseHandle(fence_event);
    fence->Release();
    list->Release();
    rtv_heap->Release();
    sampler_heap->Release();
    heap->Release();
    bundle->Release();
    bundle_allocator->Release();
    texels->Release();
    volume_texture->Release();
    line_texture->Release();
    scale->Release();
    written_array->Release();
    written_texture->Release();
    written_buffer->Release();
    readback->Release();
    output->Release();
    source->Release();
    textures[1]->Release();
    textures[0]->Release();
    pipeline->Release();
    root->Release();
    allocator->Release();
    queue->Release();
    device->Release();
    return wrong == 0 ? 0 : 1;
}
