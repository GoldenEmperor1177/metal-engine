// Asks which formats a shader can load through a typed UAV, then does it: for each one a 4x4
// texture is filled with a known value, a compute shader loads every texel and stores a value
// computed from it, and the texels are read back and compared. R11G11B10, which Metal cannot load
// and store in one binding, is also checked as a texture array and as a typed buffer.
#include <d3d12.h>
#include <dxgi1_4.h>
#include <metal_engine.h>

#include <cstdint>
#include <cstdio>
#include <cstring>

#ifdef ME_DXBC
#include "typedload_dxbc_shaders.h"
#else
#include "typedload_shaders.h"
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

constexpr UINT kRowPitch = 256;
constexpr UINT kSide = 4;
constexpr UINT kSlot = kSide * kRowPitch; // one case's rows in the upload and readback buffers

enum Kind { Float, Uint, Sint, Color };

// Every channel of every texel starts as `before` and has to end as `after`.
struct Case {
    const char* name;
    DXGI_FORMAT format;
    Kind kind;
    UINT channels;
    UINT channel_bytes;
    uint32_t before;
    uint32_t after;
};

// 1.5 doubles to 3.0, 32/255 to 64/255, 5 becomes 11 and -5 becomes -9.
constexpr uint32_t kFloatBefore = 0x3FC00000, kFloatAfter = 0x40400000;
constexpr uint32_t kHalfBefore = 0x3E00, kHalfAfter = 0x4200;
constexpr uint32_t kMinus5 = 0xFFFFFFFB, kMinus9 = 0xFFFFFFF7;

// R11G11B10 words with a different value in each channel: (1.5, 0.5, 4) doubles to (3, 1, 8).
constexpr uint32_t kPackedBefore = 0x3E0u | (0x380u << 11) | (0x220u << 22);
constexpr uint32_t kPackedAfter = 0x420u | (0x3C0u << 11) | (0x240u << 22);

const Case kCases[] = {
    // The first two are repacked; the shader the second shares with R32_FLOAT must not stay so.
    {"R11G11B10_FLOAT as float3", DXGI_FORMAT_R11G11B10_FLOAT, Color, 1, 4, kPackedBefore,
     kPackedAfter},
    {"R11G11B10_FLOAT as float4", DXGI_FORMAT_R11G11B10_FLOAT, Float, 1, 4, kPackedBefore,
     kPackedAfter},
    {"R32_FLOAT", DXGI_FORMAT_R32_FLOAT, Float, 1, 4, kFloatBefore, kFloatAfter},
    {"R32_UINT", DXGI_FORMAT_R32_UINT, Uint, 1, 4, 5, 11},
    {"R32_SINT", DXGI_FORMAT_R32_SINT, Sint, 1, 4, kMinus5, kMinus9},
    {"R32G32B32A32_FLOAT", DXGI_FORMAT_R32G32B32A32_FLOAT, Float, 4, 4, kFloatBefore, kFloatAfter},
    {"R32G32B32A32_UINT", DXGI_FORMAT_R32G32B32A32_UINT, Uint, 4, 4, 5, 11},
    {"R32G32B32A32_SINT", DXGI_FORMAT_R32G32B32A32_SINT, Sint, 4, 4, kMinus5, kMinus9},
    {"R16G16B16A16_FLOAT", DXGI_FORMAT_R16G16B16A16_FLOAT, Float, 4, 2, kHalfBefore, kHalfAfter},
    {"R16G16B16A16_UINT", DXGI_FORMAT_R16G16B16A16_UINT, Uint, 4, 2, 5, 11},
    {"R16G16B16A16_SINT", DXGI_FORMAT_R16G16B16A16_SINT, Sint, 4, 2, kMinus5, kMinus9},
    {"R8G8B8A8_UNORM", DXGI_FORMAT_R8G8B8A8_UNORM, Float, 4, 1, 32, 64},
    {"R8G8B8A8_UINT", DXGI_FORMAT_R8G8B8A8_UINT, Uint, 4, 1, 5, 11},
    {"R8G8B8A8_SINT", DXGI_FORMAT_R8G8B8A8_SINT, Sint, 4, 1, kMinus5, kMinus9},
    {"R16_FLOAT", DXGI_FORMAT_R16_FLOAT, Float, 1, 2, kHalfBefore, kHalfAfter},
    {"R16_UINT", DXGI_FORMAT_R16_UINT, Uint, 1, 2, 5, 11},
    {"R16_SINT", DXGI_FORMAT_R16_SINT, Sint, 1, 2, kMinus5, kMinus9},
    {"R8_UNORM", DXGI_FORMAT_R8_UNORM, Float, 1, 1, 32, 64},
    {"R8_UINT", DXGI_FORMAT_R8_UINT, Uint, 1, 1, 5, 11},
    {"R8_SINT", DXGI_FORMAT_R8_SINT, Sint, 1, 1, kMinus5, kMinus9},
};
constexpr UINT kCount = sizeof(kCases) / sizeof(kCases[0]);

void print_diagnostic(const char* message) {
    std::fprintf(stderr, "metal-engine: %s\n", message);
}

bool loads(ID3D12Device* device, DXGI_FORMAT format) {
    D3D12_FEATURE_DATA_FORMAT_SUPPORT support = {};
    support.Format = format;
    return SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &support,
                                                 sizeof(support))) &&
           (support.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_LOAD) != 0;
}

ID3D12Resource* make_buffer(ID3D12Device* device, UINT64 size, D3D12_HEAP_TYPE type) {
    D3D12_HEAP_PROPERTIES heap = {};
    heap.Type = type;
    D3D12_RESOURCE_DESC desc = {};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = size;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ID3D12Resource* buffer = nullptr;
    // D3D12 wants upload resources in GENERIC_READ and readback ones in COPY_DEST.
    const D3D12_RESOURCE_STATES state =
        heap.Type == D3D12_HEAP_TYPE_UPLOAD     ? D3D12_RESOURCE_STATE_GENERIC_READ
        : heap.Type == D3D12_HEAP_TYPE_READBACK ? D3D12_RESOURCE_STATE_COPY_DEST
                                                : D3D12_RESOURCE_STATE_COMMON;
    device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr,
                                    IID_PPV_ARGS(&buffer));
    return buffer;
}

} // namespace

int main() {
    ME_SetLogCallback(print_diagnostic);
    ID3D12Device* device = nullptr;
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)));

    D3D12_FEATURE_DATA_D3D12_OPTIONS options = {};
    CHECK(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &options, sizeof(options)));
    if (options.TypedUAVLoadAdditionalFormats == FALSE) {
        std::fprintf(stderr, "this GPU reports no additional typed load formats\n");
        return 1;
    }
    for (const Case& c : kCases) {
        if (!loads(device, c.format)) {
#ifdef ME_NATIVE_D3D12
            // On Direct3D 12 itself a GPU may lack some of the formats; Metal Engine reports all.
            std::printf("typedload: %s is not reported by this GPU, nothing to compare\n", c.name);
            return 0;
#else
            std::fprintf(stderr, "%s is not reported\n", c.name);
            return 1;
#endif
        }
    }

    D3D12_COMMAND_QUEUE_DESC queue_desc = {};
    ID3D12CommandQueue* queue = nullptr;
    CHECK(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)));
    ID3D12CommandAllocator* allocator = nullptr;
    CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)));

    D3D12_DESCRIPTOR_RANGE range = {};
    range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    range.NumDescriptors = 1;
    D3D12_ROOT_PARAMETER parameter = {};
    parameter.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameter.DescriptorTable = {1, &range};
    D3D12_ROOT_SIGNATURE_DESC root_desc = {};
    root_desc.NumParameters = 1;
    root_desc.pParameters = &parameter;
    ID3DBlob* blob = nullptr;
    CHECK(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, nullptr));
    ID3D12RootSignature* root = nullptr;
    CHECK(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                      IID_PPV_ARGS(&root)));
    blob->Release();

    const D3D12_SHADER_BYTECODE shaders[] = {
        {kLoadFloatCS, kLoadFloatCSSize},   {kLoadUintCS, kLoadUintCSSize},
        {kLoadSintCS, kLoadSintCSSize},     {kLoadColorCS, kLoadColorCSSize},
        {kLoadLayersCS, kLoadLayersCSSize}, {kLoadBufferCS, kLoadBufferCSSize}};
    constexpr UINT kPipelines = sizeof(shaders) / sizeof(shaders[0]);
    constexpr UINT kLayersPipeline = 4;
    constexpr UINT kBufferPipeline = 5;
    ID3D12PipelineState* pipelines[kPipelines] = {};
    for (UINT i = 0; i < kPipelines; ++i) {
        D3D12_COMPUTE_PIPELINE_STATE_DESC desc = {};
        desc.pRootSignature = root;
        desc.CS = shaders[i];
        CHECK(device->CreateComputePipelineState(&desc, IID_PPV_ARGS(&pipelines[i])));
    }

    D3D12_DESCRIPTOR_HEAP_DESC heap_desc = {};
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heap_desc.NumDescriptors = kCount + 2; // the array and the buffer
    heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    ID3D12DescriptorHeap* heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&heap)));
    const UINT step = device->GetDescriptorHandleIncrementSize(heap_desc.Type);

    ID3D12Resource* upload =
        make_buffer(device, UINT64{kCount + 2} * kSlot, D3D12_HEAP_TYPE_UPLOAD);
    ID3D12Resource* readback =
        make_buffer(device, UINT64{kCount + 4} * kSlot, D3D12_HEAP_TYPE_READBACK);
    unsigned char* mapped = nullptr;
    CHECK(upload->Map(0, nullptr, reinterpret_cast<void**>(&mapped)));
    std::memset(mapped, 0, size_t{kCount} * kSlot);
    for (UINT i = 0; i < kCount; ++i) {
        const Case& c = kCases[i];
        for (UINT y = 0; y < kSide; ++y) {
            unsigned char* row = mapped + size_t{i} * kSlot + size_t{y} * kRowPitch;
            for (UINT n = 0; n < kSide * c.channels; ++n) {
                std::memcpy(row + size_t{n} * c.channel_bytes, &c.before, c.channel_bytes);
            }
        }
    }
    // The array's two layers and the buffer follow the cases. Layer 1 starts doubled, so that a
    // swap is visible.
    const uint32_t slots[] = {kPackedBefore, kPackedAfter};
    for (UINT layer = 0; layer < 2; ++layer) {
        for (UINT y = 0; y < kSide; ++y) {
            unsigned char* row = mapped + size_t{kCount + layer} * kSlot + size_t{y} * kRowPitch;
            for (UINT x = 0; x < kSide; ++x) {
                std::memcpy(row + size_t{x} * 4, &slots[layer], 4);
            }
        }
    }
    constexpr UINT kElements = 16;
    // The buffer's elements are in the first row of the first array slot.
    for (UINT n = kSide; n < kElements; ++n) {
        std::memcpy(mapped + size_t{kCount} * kSlot + size_t{n} * 4, &kPackedBefore, 4);
    }
    upload->Unmap(0, nullptr);

    ID3D12GraphicsCommandList* list = nullptr;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, nullptr,
                                    IID_PPV_ARGS(&list)));
    ID3D12DescriptorHeap* heaps[] = {heap};
    list->SetDescriptorHeaps(1, heaps);
    list->SetComputeRootSignature(root);
    D3D12_CPU_DESCRIPTOR_HANDLE cpu = heap->GetCPUDescriptorHandleForHeapStart();
    D3D12_GPU_DESCRIPTOR_HANDLE gpu = heap->GetGPUDescriptorHandleForHeapStart();
    ID3D12Resource* textures[kCount] = {};
    for (UINT i = 0; i < kCount; ++i) {
        const Case& c = kCases[i];
        D3D12_HEAP_PROPERTIES default_heap = {};
        default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC desc = {};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Width = kSide;
        desc.Height = kSide;
        desc.DepthOrArraySize = 1;
        desc.MipLevels = 1;
        desc.Format = c.format;
        desc.SampleDesc.Count = 1;
        desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &desc,
                                              D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                              IID_PPV_ARGS(&textures[i])));
        D3D12_TEXTURE_COPY_LOCATION texture = {};
        texture.pResource = textures[i];
        texture.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        D3D12_TEXTURE_COPY_LOCATION buffer = {};
        buffer.pResource = upload;
        buffer.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        buffer.PlacedFootprint.Offset = UINT64{i} * kSlot;
        buffer.PlacedFootprint.Footprint = {c.format, kSide, kSide, 1, kRowPitch};
        list->CopyTextureRegion(&texture, 0, 0, 0, &buffer, nullptr);

        D3D12_RESOURCE_BARRIER barrier = {};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition.pResource = textures[i];
        barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
        barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        list->ResourceBarrier(1, &barrier);
        device->CreateUnorderedAccessView(textures[i], nullptr, nullptr, cpu);
        list->SetPipelineState(pipelines[c.kind]);
        list->SetComputeRootDescriptorTable(0, gpu);
        list->Dispatch(1, 1, 1);
        barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
        list->ResourceBarrier(1, &barrier);

        buffer.pResource = readback;
        list->CopyTextureRegion(&buffer, 0, 0, 0, &texture, nullptr);
        cpu.ptr += step;
        gpu.ptr += step;
    }

    // A two-layer array.
    D3D12_HEAP_PROPERTIES default_heap = {};
    default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC array_desc = textures[0]->GetDesc();
    array_desc.DepthOrArraySize = 2;
    ID3D12Resource* layers = nullptr;
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &array_desc,
                                          D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                          IID_PPV_ARGS(&layers)));
    D3D12_TEXTURE_COPY_LOCATION texture = {};
    texture.pResource = layers;
    texture.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    D3D12_TEXTURE_COPY_LOCATION buffer = {};
    buffer.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    buffer.PlacedFootprint.Footprint = {DXGI_FORMAT_R11G11B10_FLOAT, kSide, kSide, 1, kRowPitch};
    for (UINT layer = 0; layer < 2; ++layer) {
        texture.SubresourceIndex = layer;
        buffer.pResource = upload;
        buffer.PlacedFootprint.Offset = UINT64{kCount + layer} * kSlot;
        list->CopyTextureRegion(&texture, 0, 0, 0, &buffer, nullptr);
    }
    device->CreateUnorderedAccessView(layers, nullptr, nullptr, cpu);
    list->SetPipelineState(pipelines[kLayersPipeline]);
    list->SetComputeRootDescriptorTable(0, gpu);
    list->Dispatch(1, 1, 1);
    for (UINT layer = 0; layer < 2; ++layer) {
        texture.SubresourceIndex = layer;
        buffer.pResource = readback;
        buffer.PlacedFootprint.Offset = UINT64{kCount + layer} * kSlot;
        list->CopyTextureRegion(&buffer, 0, 0, 0, &texture, nullptr);
    }
    cpu.ptr += step;
    gpu.ptr += step;

    // A typed buffer of the same words.
    D3D12_RESOURCE_DESC elements_desc = upload->GetDesc();
    elements_desc.Width = UINT64{kElements} * 4;
    elements_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    ID3D12Resource* elements = nullptr;
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &elements_desc,
                                          D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                          IID_PPV_ARGS(&elements)));
    list->CopyBufferRegion(elements, 0, upload, UINT64{kCount} * kSlot, UINT64{kElements} * 4);
    D3D12_UNORDERED_ACCESS_VIEW_DESC elements_view = {};
    elements_view.Format = DXGI_FORMAT_R11G11B10_FLOAT;
    elements_view.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
    elements_view.Buffer.NumElements = kElements;
    device->CreateUnorderedAccessView(elements, nullptr, &elements_view, cpu);
    list->SetPipelineState(pipelines[kBufferPipeline]);
    list->SetComputeRootDescriptorTable(0, gpu);
    list->Dispatch(1, 1, 1);
    list->CopyBufferRegion(readback, UINT64{kCount + 2} * kSlot, elements, 0,
                           UINT64{kElements} * 4);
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

    CHECK(readback->Map(0, nullptr, reinterpret_cast<void**>(&mapped)));
    UINT wrong = 0;
    for (UINT i = 0; i < kCount; ++i) {
        const Case& c = kCases[i];
        bool match = true;
        for (UINT y = 0; y < kSide; ++y) {
            const unsigned char* row = mapped + size_t{i} * kSlot + size_t{y} * kRowPitch;
            for (UINT n = 0; n < kSide * c.channels; ++n) {
                match = match && std::memcmp(row + size_t{n} * c.channel_bytes, &c.after,
                                             c.channel_bytes) == 0;
            }
        }
        if (!match) {
            uint32_t got = 0;
            std::memcpy(&got, mapped + size_t{i} * kSlot, c.channel_bytes);
            std::printf("%s: first channel is 0x%x, wanted 0x%x\n", c.name, got, c.after);
            ++wrong;
        }
    }
    // Layer 0 now holds layer 1 doubled, which is (6, 2, 16), and layer 1 holds layer 0 doubled.
    const uint32_t swapped[] = {0x460u | (0x400u << 11) | (0x260u << 22), kPackedAfter};
    for (UINT layer = 0; layer < 2; ++layer) {
        uint32_t got = 0;
        std::memcpy(&got, mapped + size_t{kCount + layer} * kSlot, 4);
        if (got != swapped[layer]) {
            std::printf("array layer %u: got 0x%08x, wanted 0x%08x\n", layer, got, swapped[layer]);
            ++wrong;
        }
    }
    for (UINT n = 0; n < kElements; ++n) {
        uint32_t got = 0;
        std::memcpy(&got, mapped + size_t{kCount + 2} * kSlot + size_t{n} * 4, 4);
        if (got != kPackedAfter) {
            std::printf("buffer element %u: got 0x%08x, wanted 0x%08x\n", n, got, kPackedAfter);
            ++wrong;
            break;
        }
    }
    readback->Unmap(0, nullptr);
    std::printf("typedload: %u wrong of %u textures, a texture array and a typed buffer\n", wrong,
                kCount);
    elements->Release();
    layers->Release();

    ME_CloseHandle(fence_event);
    fence->Release();
    list->Release();
    for (ID3D12Resource* texture : textures) {
        texture->Release();
    }
    readback->Release();
    upload->Release();
    heap->Release();
    for (ID3D12PipelineState* pipeline : pipelines) {
        pipeline->Release();
    }
    root->Release();
    allocator->Release();
    queue->Release();
    device->Release();
    return wrong == 0 ? 0 : 1;
}
