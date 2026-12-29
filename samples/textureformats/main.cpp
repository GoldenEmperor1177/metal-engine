// Creates a 4x4 texture in each of a set of formats, uploads known bytes, reads the first texel in
// a compute shader and checks the value. Compressed formats get a block whose decoded color is
// known from the format's definition.
#include <d3d12.h>
#include <dxgi1_4.h>
#include <metal_engine.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

#ifdef ME_DXBC
#include "textureformats_dxbc_shaders.h"
#else
#include "textureformats_shaders.h"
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

struct Case {
    const char* name;
    DXGI_FORMAT format;
    unsigned char bytes[16]; // the first texel, or the first block
    float expected[4];
    float tolerance;
    bool integers;
};

// A BC6H block in the mode with one pair of 10-bit endpoints (mode bits 00011). With every index
// zero, all texels have the first endpoint's color.
void bc6h_block(unsigned char* out, uint32_t red, uint32_t green, uint32_t blue) {
    uint64_t low = 3;
    low |= uint64_t{red} << 5;
    low |= uint64_t{green} << 15;
    low |= uint64_t{blue} << 25;
    std::memset(out, 0, 16);
    std::memcpy(out, &low, sizeof(low));
}

void print_diagnostic(const char* message) {
    std::fprintf(stderr, "metal-engine: %s\n", message);
}

ID3D12Resource* make_buffer(ID3D12Device* device, UINT64 size, D3D12_HEAP_TYPE type,
                            D3D12_RESOURCE_FLAGS flags) {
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
    desc.Flags = flags;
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
    const float third = 1.0f / 3.0f;
    Case cases[] = {
        {"R8_UNORM", DXGI_FORMAT_R8_UNORM, {51}, {0.2f, 0, 0, 1}, 1e-5f, false},
        {"R8_SNORM", DXGI_FORMAT_R8_SNORM, {0x81}, {-1, 0, 0, 1}, 1e-5f, false},
        {"R8G8_SNORM", DXGI_FORMAT_R8G8_SNORM, {127, 0x81}, {1, -1, 0, 1}, 1e-5f, false},
        {"R16_SNORM", DXGI_FORMAT_R16_SNORM, {0xff, 0x7f}, {1, 0, 0, 1}, 1e-5f, false},
        {"R16G16_SNORM",
         DXGI_FORMAT_R16G16_SNORM,
         {0xff, 0x7f, 0x01, 0x80},
         {1, -1, 0, 1},
         1e-5f,
         false},
        {"A8_UNORM", DXGI_FORMAT_A8_UNORM, {51}, {0, 0, 0, 0.2f}, 1e-5f, false},
        // 1023, 0, 341 and 1 packed from the low bits up.
        {"R10G10B10A2_UNORM",
         DXGI_FORMAT_R10G10B10A2_UNORM,
         {0xff, 0x03, 0x50, 0x55},
         {1, 0, third, third},
         1e-5f,
         false},
        {"R10G10B10A2_UINT",
         DXGI_FORMAT_R10G10B10A2_UINT,
         {0xff, 0x03, 0x50, 0x55},
         {1023, 0, 341, 1},
         1e-5f,
         true},
        // Mantissas 256, 128 and 64 with exponent 16: 1.0, 0.5 and 0.25.
        {"R9G9B9E5_SHAREDEXP",
         DXGI_FORMAT_R9G9B9E5_SHAREDEXP,
         {0x00, 0x01, 0x01, 0x81},
         {1, 0.5f, 0.25f, 1},
         1e-5f,
         false},
        // Both endpoints in the first two bytes, every index zero.
        {"BC4_UNORM", DXGI_FORMAT_BC4_UNORM, {255, 0}, {1, 0, 0, 1}, 1e-5f, false},
        {"BC4_SNORM", DXGI_FORMAT_BC4_SNORM, {0x81, 0x81}, {-1, 0, 0, 1}, 1e-5f, false},
        {"BC5_SNORM",
         DXGI_FORMAT_BC5_SNORM,
         {127, 127, 0, 0, 0, 0, 0, 0, 0x81, 0x81},
         {1, -1, 0, 1},
         1e-5f,
         false},
        {"BC6H_UF16", DXGI_FORMAT_BC6H_UF16, {}, {1, 0, 1, 1}, 0.01f, false},
        {"BC6H_SF16", DXGI_FORMAT_BC6H_SF16, {}, {1, -1, 0, 1}, 0.01f, false},
    };
    constexpr UINT kCount = sizeof(cases) / sizeof(cases[0]);
    // 495 decodes to 1.0 in the unsigned form; 247 is the nearest to 1.0 in the signed one, and
    // its two's complement in ten bits is -247.
    bc6h_block(cases[kCount - 2].bytes, 495, 0, 495);
    bc6h_block(cases[kCount - 1].bytes, 247, 1024 - 247, 0);

    ME_SetLogCallback(print_diagnostic);
    ID3D12Device* device = nullptr;
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)));
    D3D12_COMMAND_QUEUE_DESC queue_desc = {};
    ID3D12CommandQueue* queue = nullptr;
    CHECK(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)));
    ID3D12CommandAllocator* allocator = nullptr;
    CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)));

    D3D12_DESCRIPTOR_RANGE range = {};
    range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    range.NumDescriptors = 1;
    D3D12_ROOT_PARAMETER parameters[2] = {};
    parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameters[0].DescriptorTable = {1, &range};
    parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    D3D12_ROOT_SIGNATURE_DESC root_desc = {};
    root_desc.NumParameters = 2;
    root_desc.pParameters = parameters;
    ID3DBlob* blob = nullptr;
    CHECK(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, nullptr));
    ID3D12RootSignature* root = nullptr;
    CHECK(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                      IID_PPV_ARGS(&root)));
    blob->Release();
    D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline_desc = {};
    pipeline_desc.pRootSignature = root;
    pipeline_desc.CS = {kReadFloatCS, kReadFloatCSSize};
    ID3D12PipelineState* read_float = nullptr;
    CHECK(device->CreateComputePipelineState(&pipeline_desc, IID_PPV_ARGS(&read_float)));
    pipeline_desc.CS = {kReadUintCS, kReadUintCSSize};
    ID3D12PipelineState* read_uint = nullptr;
    CHECK(device->CreateComputePipelineState(&pipeline_desc, IID_PPV_ARGS(&read_uint)));

    D3D12_DESCRIPTOR_HEAP_DESC heap_desc = {};
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heap_desc.NumDescriptors = kCount;
    heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    ID3D12DescriptorHeap* heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&heap)));
    const UINT step = device->GetDescriptorHandleIncrementSize(heap_desc.Type);

    // Each case has its own four rows of the upload buffer and its own slot of the results.
    ID3D12Resource* upload = make_buffer(device, UINT64{kCount} * kSide * kRowPitch,
                                         D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_FLAG_NONE);
    ID3D12Resource* output = make_buffer(device, UINT64{kCount} * 256, D3D12_HEAP_TYPE_DEFAULT,
                                         D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    ID3D12Resource* readback = make_buffer(device, UINT64{kCount} * 256, D3D12_HEAP_TYPE_READBACK,
                                           D3D12_RESOURCE_FLAG_NONE);
    unsigned char* mapped = nullptr;
    CHECK(upload->Map(0, nullptr, reinterpret_cast<void**>(&mapped)));
    std::memset(mapped, 0, size_t{kCount} * kSide * kRowPitch);
    for (UINT i = 0; i < kCount; ++i) {
        std::memcpy(mapped + size_t{i} * kSide * kRowPitch, cases[i].bytes, 16);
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
        D3D12_HEAP_PROPERTIES default_heap = {};
        default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC desc = {};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Width = kSide;
        desc.Height = kSide;
        desc.DepthOrArraySize = 1;
        desc.MipLevels = 1;
        desc.Format = cases[i].format;
        desc.SampleDesc.Count = 1;
        if (FAILED(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &desc,
                                                   D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                   IID_PPV_ARGS(&textures[i])))) {
            std::fprintf(stderr, "no texture for %s\n", cases[i].name);
            return 1;
        }
        D3D12_TEXTURE_COPY_LOCATION destination = {};
        destination.pResource = textures[i];
        destination.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        D3D12_TEXTURE_COPY_LOCATION source = {};
        source.pResource = upload;
        source.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        source.PlacedFootprint.Offset = UINT64{i} * kSide * kRowPitch;
        source.PlacedFootprint.Footprint = {cases[i].format, kSide, kSide, 1, kRowPitch};
        list->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
        device->CreateShaderResourceView(textures[i], nullptr, cpu);
        list->SetPipelineState(cases[i].integers ? read_uint : read_float);
        list->SetComputeRootDescriptorTable(0, gpu);
        list->SetComputeRootUnorderedAccessView(1,
                                                output->GetGPUVirtualAddress() + UINT64{i} * 256);
        list->Dispatch(1, 1, 1);
        cpu.ptr += step;
        gpu.ptr += step;
    }
    list->CopyBufferRegion(readback, 0, output, 0, UINT64{kCount} * 256);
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
        float got[4];
        std::memcpy(got, mapped + size_t{i} * 256, sizeof(got));
        bool match = true;
        for (unsigned c = 0; c < 4; ++c) {
            match = match && std::fabs(got[c] - cases[i].expected[c]) <= cases[i].tolerance;
        }
        if (!match) {
            std::printf("%s: got %f %f %f %f\n", cases[i].name, got[0], got[1], got[2], got[3]);
            ++wrong;
        }
    }
    readback->Unmap(0, nullptr);
    std::printf("textureformats: %u of %u formats wrong\n", wrong, kCount);

    ME_CloseHandle(fence_event);
    fence->Release();
    list->Release();
    for (ID3D12Resource* texture : textures) {
        texture->Release();
    }
    readback->Release();
    output->Release();
    upload->Release();
    heap->Release();
    read_uint->Release();
    read_float->Release();
    root->Release();
    allocator->Release();
    queue->Release();
    device->Release();
    return wrong == 0 ? 0 : 1;
}
