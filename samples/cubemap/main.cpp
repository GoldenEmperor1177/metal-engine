// Samples a cube map and a texture array from a compute shader. Every cube face and array layer is
// one solid color, so the nine samples written to a buffer tell whether each view reads the right
// layer.
#include <d3d12.h>
#include <dxgi1_4.h>
#include <metal_engine.h>

#include <cmath>
#include <cstdio>
#include <cstring>

#ifdef ME_DXBC
#include "cubemap_dxbc_shaders.h"
#else
#include "cubemap_shaders.h"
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

void print_diagnostic(const char* message) {
    std::fprintf(stderr, "metal-engine: %s\n", message);
}

constexpr UINT kSize = 4;    // texels on a side
constexpr UINT kPitch = 256; // row pitch of a copy, the D3D12 minimum
constexpr UINT kSlot = 1024; // bytes reserved for one subresource in the upload buffer
constexpr UINT kCubeFaces = 6;
constexpr UINT kArrayLayers = 3;
constexpr UINT kSubresources = kCubeFaces + kArrayLayers;

// The color of subresource n: distinct on every channel pattern so a mix-up shows.
void color_of(UINT n, unsigned char rgba[4]) {
    rgba[0] = static_cast<unsigned char>(20 + 25 * n);
    rgba[1] = static_cast<unsigned char>(250 - 20 * n);
    rgba[2] = static_cast<unsigned char>(n % 2 == 0 ? 200 : 40);
    rgba[3] = 255;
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

    // One table: two shader resource views and an unordered access view; a static point sampler.
    D3D12_DESCRIPTOR_RANGE ranges[2] = {};
    ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    ranges[0].NumDescriptors = 2;
    ranges[0].OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;
    ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    ranges[1].NumDescriptors = 1;
    ranges[1].OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;
    D3D12_ROOT_PARAMETER root_parameter = {};
    root_parameter.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    root_parameter.DescriptorTable = {2, ranges};
    root_parameter.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    D3D12_STATIC_SAMPLER_DESC sampler = {};
    sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.MaxLOD = D3D12_FLOAT32_MAX;
    sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    D3D12_ROOT_SIGNATURE_DESC root_desc = {};
    root_desc.NumParameters = 1;
    root_desc.pParameters = &root_parameter;
    root_desc.NumStaticSamplers = 1;
    root_desc.pStaticSamplers = &sampler;
    ID3DBlob* signature = nullptr;
    ID3DBlob* errors = nullptr;
    CHECK(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &signature,
                                      &errors));
    ID3D12RootSignature* root_signature = nullptr;
    CHECK(device->CreateRootSignature(0, signature->GetBufferPointer(), signature->GetBufferSize(),
                                      IID_PPV_ARGS(&root_signature)));
    D3D12_COMPUTE_PIPELINE_STATE_DESC pso_desc = {};
    pso_desc.pRootSignature = root_signature;
    pso_desc.CS = {kCubeMapCS, kCubeMapCSSize};
    ID3D12PipelineState* pipeline = nullptr;
    CHECK(device->CreateComputePipelineState(&pso_desc, IID_PPV_ARGS(&pipeline)));

    D3D12_HEAP_PROPERTIES default_heap = {};
    default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_HEAP_PROPERTIES upload_heap = {};
    upload_heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_HEAP_PROPERTIES readback_heap = {};
    readback_heap.Type = D3D12_HEAP_TYPE_READBACK;

    D3D12_RESOURCE_DESC texture_desc = {};
    texture_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    texture_desc.Width = kSize;
    texture_desc.Height = kSize;
    texture_desc.MipLevels = 1;
    texture_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    texture_desc.SampleDesc.Count = 1;
    ID3D12Resource* cube = nullptr;
    texture_desc.DepthOrArraySize = kCubeFaces;
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &texture_desc,
                                          D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                          IID_PPV_ARGS(&cube)));
    ID3D12Resource* layers = nullptr;
    texture_desc.DepthOrArraySize = kArrayLayers;
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &texture_desc,
                                          D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                          IID_PPV_ARGS(&layers)));

    D3D12_RESOURCE_DESC buffer_desc = {};
    buffer_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer_desc.Width = UINT64{kSubresources} * kSlot;
    buffer_desc.Height = 1;
    buffer_desc.DepthOrArraySize = 1;
    buffer_desc.MipLevels = 1;
    buffer_desc.SampleDesc.Count = 1;
    buffer_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ID3D12Resource* upload = nullptr;
    CHECK(device->CreateCommittedResource(&upload_heap, D3D12_HEAP_FLAG_NONE, &buffer_desc,
                                          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                          IID_PPV_ARGS(&upload)));
    unsigned char* mapped = nullptr;
    CHECK(upload->Map(0, nullptr, reinterpret_cast<void**>(&mapped)));
    std::memset(mapped, 0, size_t{kSubresources} * kSlot);
    for (UINT n = 0; n < kSubresources; ++n) {
        unsigned char rgba[4];
        color_of(n, rgba);
        for (UINT y = 0; y < kSize; ++y) {
            for (UINT x = 0; x < kSize; ++x) {
                std::memcpy(mapped + size_t{n} * kSlot + size_t{y} * kPitch + size_t{x} * 4, rgba,
                            4);
            }
        }
    }
    upload->Unmap(0, nullptr);

    D3D12_RESOURCE_DESC output_desc = buffer_desc;
    output_desc.Width = UINT64{9} * 4 * sizeof(float);
    output_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    ID3D12Resource* output = nullptr;
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &output_desc,
                                          D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr,
                                          IID_PPV_ARGS(&output)));
    D3D12_RESOURCE_DESC readback_desc = buffer_desc;
    readback_desc.Width = output_desc.Width;
    ID3D12Resource* readback = nullptr;
    CHECK(device->CreateCommittedResource(&readback_heap, D3D12_HEAP_FLAG_NONE, &readback_desc,
                                          D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                          IID_PPV_ARGS(&readback)));

    D3D12_DESCRIPTOR_HEAP_DESC heap_desc = {};
    heap_desc.NumDescriptors = 3;
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    ID3D12DescriptorHeap* heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&heap)));
    const UINT step =
        device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    D3D12_CPU_DESCRIPTOR_HANDLE cpu = heap->GetCPUDescriptorHandleForHeapStart();
    D3D12_SHADER_RESOURCE_VIEW_DESC cube_view = {};
    cube_view.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    cube_view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURECUBE;
    cube_view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    cube_view.TextureCube.MipLevels = 1;
    device->CreateShaderResourceView(cube, &cube_view, cpu);
    cpu.ptr += step;
    D3D12_SHADER_RESOURCE_VIEW_DESC array_view = {};
    array_view.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    array_view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
    array_view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    array_view.Texture2DArray.MipLevels = 1;
    array_view.Texture2DArray.ArraySize = kArrayLayers;
    device->CreateShaderResourceView(layers, &array_view, cpu);
    cpu.ptr += step;
    D3D12_UNORDERED_ACCESS_VIEW_DESC uav_desc = {};
    uav_desc.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
    uav_desc.Buffer.NumElements = 9;
    uav_desc.Buffer.StructureByteStride = 4 * sizeof(float);
    device->CreateUnorderedAccessView(output, nullptr, &uav_desc, cpu);

    ID3D12GraphicsCommandList* list = nullptr;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, pipeline,
                                    IID_PPV_ARGS(&list)));
    // Upload every face and layer, one subresource at a time.
    for (UINT n = 0; n < kSubresources; ++n) {
        D3D12_TEXTURE_COPY_LOCATION destination = {};
        destination.pResource = n < kCubeFaces ? cube : layers;
        destination.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        destination.SubresourceIndex = n < kCubeFaces ? n : n - kCubeFaces;
        D3D12_TEXTURE_COPY_LOCATION source = {};
        source.pResource = upload;
        source.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        source.PlacedFootprint.Offset = UINT64{n} * kSlot;
        source.PlacedFootprint.Footprint = {DXGI_FORMAT_R8G8B8A8_UNORM, kSize, kSize, 1, kPitch};
        list->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
    }
    list->SetComputeRootSignature(root_signature);
    ID3D12DescriptorHeap* heaps[] = {heap};
    list->SetDescriptorHeaps(1, heaps);
    list->SetComputeRootDescriptorTable(0, heap->GetGPUDescriptorHandleForHeapStart());
    list->Dispatch(1, 1, 1);
    list->CopyBufferRegion(readback, 0, output, 0, output_desc.Width);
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

    const float* result = nullptr;
    CHECK(readback->Map(0, nullptr, reinterpret_cast<void**>(const_cast<float**>(&result))));
    UINT wrong = 0;
    for (UINT n = 0; n < kSubresources; ++n) {
        unsigned char rgba[4];
        color_of(n, rgba);
        for (UINT c = 0; c < 4; ++c) {
            const float got = result[n * 4 + c];
            if (std::fabs(got - rgba[c] / 255.0f) > 0.5f / 255.0f) {
                ++wrong;
                std::fprintf(stderr, "sample %u channel %u: got %f, wanted %f\n", n, c, got,
                             rgba[c] / 255.0f);
            }
        }
    }
    std::printf("cubemap: %u of %u channels wrong\n", wrong, kSubresources * 4);
    readback->Unmap(0, nullptr);

    ME_CloseHandle(fence_event);
    fence->Release();
    list->Release();
    heap->Release();
    readback->Release();
    output->Release();
    upload->Release();
    layers->Release();
    cube->Release();
    pipeline->Release();
    root_signature->Release();
    signature->Release();
    allocator->Release();
    queue->Release();
    device->Release();
    return wrong == 0 ? 0 : 1;
}
