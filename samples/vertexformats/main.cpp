// Draws once with every supported vertex format and checks the four values the vertex shader read.
#include <d3d12.h>
#include <dxgi1_4.h>
#include <metal_engine.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

#ifdef ME_DXBC
#include "vertexformats_dxbc_shaders.h"
#else
#include "vertexformats_shaders.h"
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

enum class Read { Float, Uint, Sint };

// How the raw bytes of one component are to be understood.
enum class Component { F32, U32, S32, F16, Unorm16, U16, Snorm16, S16, Unorm8, U8, Snorm8, S8 };

struct Case {
    const char* name;
    DXGI_FORMAT format;
    Component component;
    unsigned count;
};

#define CASE(format, component, count) {#format, DXGI_FORMAT_##format, Component::component, count}

const Case kCases[] = {
    CASE(R32G32B32A32_FLOAT, F32, 4),
    CASE(R32G32B32_FLOAT, F32, 3),
    CASE(R32G32_FLOAT, F32, 2),
    CASE(R32_FLOAT, F32, 1),
    CASE(R32G32B32A32_UINT, U32, 4),
    CASE(R32G32B32_UINT, U32, 3),
    CASE(R32G32_UINT, U32, 2),
    CASE(R32_UINT, U32, 1),
    CASE(R32G32B32A32_SINT, S32, 4),
    CASE(R32G32B32_SINT, S32, 3),
    CASE(R32G32_SINT, S32, 2),
    CASE(R32_SINT, S32, 1),
    CASE(R16G16B16A16_FLOAT, F16, 4),
    CASE(R16G16_FLOAT, F16, 2),
    CASE(R16_FLOAT, F16, 1),
    CASE(R16G16B16A16_UNORM, Unorm16, 4),
    CASE(R16G16_UNORM, Unorm16, 2),
    CASE(R16_UNORM, Unorm16, 1),
    CASE(R16G16B16A16_UINT, U16, 4),
    CASE(R16G16_UINT, U16, 2),
    CASE(R16_UINT, U16, 1),
    CASE(R16G16B16A16_SNORM, Snorm16, 4),
    CASE(R16G16_SNORM, Snorm16, 2),
    CASE(R16_SNORM, Snorm16, 1),
    CASE(R16G16B16A16_SINT, S16, 4),
    CASE(R16G16_SINT, S16, 2),
    CASE(R16_SINT, S16, 1),
    CASE(R8G8B8A8_UNORM, Unorm8, 4),
    CASE(R8G8_UNORM, Unorm8, 2),
    CASE(R8_UNORM, Unorm8, 1),
    CASE(R8G8B8A8_UINT, U8, 4),
    CASE(R8G8_UINT, U8, 2),
    CASE(R8_UINT, U8, 1),
    CASE(R8G8B8A8_SNORM, Snorm8, 4),
    CASE(R8G8_SNORM, Snorm8, 2),
    CASE(R8_SNORM, Snorm8, 1),
    CASE(R8G8B8A8_SINT, S8, 4),
    CASE(R8G8_SINT, S8, 2),
    CASE(R8_SINT, S8, 1),
    CASE(B8G8R8A8_UNORM, Unorm8, 4),
    CASE(R10G10B10A2_UNORM, Unorm8, 4), // packed; filled in separately
};
constexpr UINT kCaseCount = sizeof(kCases) / sizeof(kCases[0]);
constexpr UINT kVertexBytes = 16;

void print_diagnostic(const char* message) {
    std::fprintf(stderr, "metal-engine: %s\n", message);
}

Read read_of(Component c) {
    switch (c) {
    case Component::U32:
    case Component::U16:
    case Component::U8:
        return Read::Uint;
    case Component::S32:
    case Component::S16:
    case Component::S8:
        return Read::Sint;
    default:
        return Read::Float;
    }
}

template <typename T> void put(unsigned char* at, unsigned index, T value) {
    std::memcpy(at + size_t{index} * sizeof(T), &value, sizeof(T));
}

// Writes the test bytes of one component and returns what the shader should see.
float store(Component c, unsigned char* vertex, unsigned index) {
    const int k = static_cast<int>(index) + 1; // 1 to 4
    switch (c) {
    case Component::F32:
        put(vertex, index, 1.5f * static_cast<float>(k));
        return 1.5f * static_cast<float>(k);
    case Component::U32:
        put(vertex, index, uint32_t(100000 * k));
        return static_cast<float>(100000 * k);
    case Component::S32:
        put(vertex, index, int32_t(-100000 * k));
        return static_cast<float>(-100000 * k);
    case Component::F16: {
        const uint16_t bits[4] = {0x3C00, 0xC000, 0x3800, 0x4400}; // 1, -2, 0.5, 4
        const float values[4] = {1.0f, -2.0f, 0.5f, 4.0f};
        put(vertex, index, bits[index]);
        return values[index];
    }
    case Component::Unorm16:
        put(vertex, index, uint16_t(13000 * k));
        return static_cast<float>(13000 * k) / 65535.0f;
    case Component::U16:
        put(vertex, index, uint16_t(13000 * k));
        return static_cast<float>(13000 * k);
    case Component::Snorm16:
        put(vertex, index, int16_t(-7000 * k));
        return static_cast<float>(-7000 * k) / 32767.0f;
    case Component::S16:
        put(vertex, index, int16_t(-7000 * k));
        return static_cast<float>(-7000 * k);
    case Component::Unorm8:
        put(vertex, index, uint8_t(60 * k));
        return static_cast<float>(60 * k) / 255.0f;
    case Component::U8:
        put(vertex, index, uint8_t(60 * k));
        return static_cast<float>(60 * k);
    case Component::Snorm8:
        put(vertex, index, int8_t(-30 * k));
        return static_cast<float>(-30 * k) / 127.0f;
    case Component::S8:
        put(vertex, index, int8_t(-30 * k));
        return static_cast<float>(-30 * k);
    }
    return 0.0f;
}

void fill(const Case& c, unsigned char* vertex, float* expected) {
    // Components the format does not have read as (0, 0, 0, 1).
    expected[0] = expected[1] = expected[2] = 0.0f;
    expected[3] = 1.0f;
    if (c.format == DXGI_FORMAT_R10G10B10A2_UNORM) {
        const uint32_t packed = 1023U | (0U << 10) | (512U << 20) | (2U << 30);
        put(vertex, 0, packed);
        expected[0] = 1.0f;
        expected[2] = 512.0f / 1023.0f;
        expected[3] = 2.0f / 3.0f;
        return;
    }
    for (unsigned i = 0; i < c.count; ++i) {
        expected[i] = store(c.component, vertex, i);
    }
    if (c.format == DXGI_FORMAT_B8G8R8A8_UNORM) {
        const float blue = expected[0];
        expected[0] = expected[2];
        expected[2] = blue;
    }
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
    D3D12_COMMAND_QUEUE_DESC queue_desc = {};
    ID3D12CommandQueue* queue = nullptr;
    CHECK(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)));
    ID3D12CommandAllocator* allocator = nullptr;
    CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)));

    D3D12_ROOT_SIGNATURE_DESC root_desc = {};
    root_desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
    ID3DBlob* blob = nullptr;
    CHECK(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, nullptr));
    ID3D12RootSignature* root = nullptr;
    CHECK(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                      IID_PPV_ARGS(&root)));
    blob->Release();

    // Three identical vertices per case.
    ID3D12Resource* vertices =
        make_buffer(device, UINT64{kCaseCount} * 3 * kVertexBytes, D3D12_HEAP_TYPE_UPLOAD);
    unsigned char* mapped_vertices = nullptr;
    CHECK(vertices->Map(0, nullptr, reinterpret_cast<void**>(&mapped_vertices)));
    float expected[kCaseCount][4];
    for (UINT i = 0; i < kCaseCount; ++i) {
        unsigned char vertex[kVertexBytes] = {};
        fill(kCases[i], vertex, expected[i]);
        for (UINT corner = 0; corner < 3; ++corner) {
            std::memcpy(mapped_vertices + size_t{i * 3 + corner} * kVertexBytes, vertex,
                        kVertexBytes);
        }
    }
    vertices->Unmap(0, nullptr);

    // One texel per case.
    D3D12_HEAP_PROPERTIES default_heap = {};
    default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC target_desc = {};
    target_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    target_desc.Width = kCaseCount;
    target_desc.Height = 1;
    target_desc.DepthOrArraySize = 1;
    target_desc.MipLevels = 1;
    target_desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    target_desc.SampleDesc.Count = 1;
    target_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    ID3D12Resource* target = nullptr;
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &target_desc,
                                          D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr,
                                          IID_PPV_ARGS(&target)));
    D3D12_DESCRIPTOR_HEAP_DESC rtv_desc = {};
    rtv_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    rtv_desc.NumDescriptors = 1;
    ID3D12DescriptorHeap* rtv_heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&rtv_desc, IID_PPV_ARGS(&rtv_heap)));
    const D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtv_heap->GetCPUDescriptorHandleForHeapStart();
    device->CreateRenderTargetView(target, nullptr, rtv);
    const UINT row_pitch = (kCaseCount * 16 + 255) / 256 * 256;
    ID3D12Resource* readback = make_buffer(device, row_pitch, D3D12_HEAP_TYPE_READBACK);

    ID3D12PipelineState* pipelines[kCaseCount] = {};
    for (UINT i = 0; i < kCaseCount; ++i) {
        const D3D12_INPUT_ELEMENT_DESC element = {
            "VALUE", 0, kCases[i].format, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0};
        const Read read = read_of(kCases[i].component);
        D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = {};
        desc.pRootSignature = root;
        desc.VS = read == Read::Float  ? D3D12_SHADER_BYTECODE{kFloatVS, kFloatVSSize}
                  : read == Read::Uint ? D3D12_SHADER_BYTECODE{kUintVS, kUintVSSize}
                                       : D3D12_SHADER_BYTECODE{kSintVS, kSintVSSize};
        desc.PS = {kPassPS, kPassPSSize};
        desc.InputLayout = {&element, 1};
        desc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        desc.SampleMask = 0xFFFFFFFF;
        desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        desc.NumRenderTargets = 1;
        desc.RTVFormats[0] = DXGI_FORMAT_R32G32B32A32_FLOAT;
        desc.SampleDesc.Count = 1;
        if (FAILED(device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&pipelines[i])))) {
            std::fprintf(stderr, "no pipeline for %s\n", kCases[i].name);
            return 1;
        }
    }

    ID3D12GraphicsCommandList* list = nullptr;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, nullptr,
                                    IID_PPV_ARGS(&list)));
    list->SetGraphicsRootSignature(root);
    list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    for (UINT i = 0; i < kCaseCount; ++i) {
        const D3D12_VIEWPORT viewport = {static_cast<float>(i), 0.0f, 1.0f, 1.0f, 0.0f, 1.0f};
        const D3D12_RECT scissor = {static_cast<LONG>(i), 0, static_cast<LONG>(i + 1), 1};
        list->RSSetViewports(1, &viewport);
        list->RSSetScissorRects(1, &scissor);
        list->SetPipelineState(pipelines[i]);
        const D3D12_VERTEX_BUFFER_VIEW view = {vertices->GetGPUVirtualAddress() +
                                                   UINT64{i} * 3 * kVertexBytes,
                                               3 * kVertexBytes, kVertexBytes};
        list->IASetVertexBuffers(0, 1, &view);
        list->DrawInstanced(3, 1, 0, 0);
    }
    D3D12_TEXTURE_COPY_LOCATION source = {};
    source.pResource = target;
    source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    D3D12_TEXTURE_COPY_LOCATION destination = {};
    destination.pResource = readback;
    destination.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    destination.PlacedFootprint.Footprint = {DXGI_FORMAT_R32G32B32A32_FLOAT, kCaseCount, 1, 1,
                                             row_pitch};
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

    void* mapped = nullptr;
    CHECK(readback->Map(0, nullptr, &mapped));
    const auto* values = static_cast<const float*>(mapped);
    UINT wrong = 0;
    for (UINT i = 0; i < kCaseCount; ++i) {
        const float* got = values + size_t{i} * 4;
        bool match = true;
        for (unsigned c = 0; c < 4; ++c) {
            match = match && std::fabs(got[c] - expected[i][c]) <= 1e-5f;
        }
        if (!match) {
            std::printf("%s: got %f %f %f %f, expected %f %f %f %f\n", kCases[i].name, got[0],
                        got[1], got[2], got[3], expected[i][0], expected[i][1], expected[i][2],
                        expected[i][3]);
            ++wrong;
        }
    }
    readback->Unmap(0, nullptr);
    std::printf("vertexformats: %u of %u formats wrong\n", wrong, kCaseCount);

    ME_CloseHandle(fence_event);
    fence->Release();
    list->Release();
    for (ID3D12PipelineState* pipeline : pipelines) {
        pipeline->Release();
    }
    readback->Release();
    rtv_heap->Release();
    target->Release();
    vertices->Release();
    root->Release();
    allocator->Release();
    queue->Release();
    device->Release();
    return wrong == 0 ? 0 : 1;
}
