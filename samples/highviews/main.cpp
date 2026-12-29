// Binds structured buffers at high shader registers in compute, vertex and pixel shaders, reads
// the results back and checks them on the CPU.
#include <d3d12.h>
#include <dxgi1_4.h>
#include <metal_engine.h>

#include <cstdio>
#include <cstring>

#ifdef ME_DXBC
#include "highviews_dxbc_shaders.h"
#else
#include "highviews_shaders.h"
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

constexpr UINT kCount = 256;
constexpr UINT kSide = 4;
constexpr UINT kRowPitch = 256;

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

ID3D12Resource* upload(ID3D12Device* device, const void* data, size_t size) {
    ID3D12Resource* buffer =
        make_buffer(device, size, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_FLAG_NONE);
    void* mapped = nullptr;
    if (buffer == nullptr || FAILED(buffer->Map(0, nullptr, &mapped))) {
        return nullptr;
    }
    std::memcpy(mapped, data, size);
    buffer->Unmap(0, nullptr);
    return buffer;
}

ID3D12RootSignature* make_root_signature(ID3D12Device* device, const D3D12_ROOT_PARAMETER* params,
                                         UINT count) {
    D3D12_ROOT_SIGNATURE_DESC desc = {};
    desc.NumParameters = count;
    desc.pParameters = params;
    ID3DBlob* blob = nullptr;
    ID3D12RootSignature* root = nullptr;
    if (SUCCEEDED(
            D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, nullptr))) {
        device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                    IID_PPV_ARGS(&root));
        blob->Release();
    }
    return root;
}

D3D12_ROOT_PARAMETER root_view(D3D12_ROOT_PARAMETER_TYPE type, UINT shader_register) {
    D3D12_ROOT_PARAMETER parameter = {};
    parameter.ParameterType = type;
    parameter.Descriptor.ShaderRegister = shader_register;
    parameter.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    return parameter;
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

    // Compute: four buffers at t0, t6, t14 and t20 with different contents.
    const UINT registers[4] = {0, 6, 14, 20};
    const UINT periods[4] = {10, 11, 13, 17};
    ID3D12Resource* inputs[4] = {};
    for (UINT k = 0; k < 4; ++k) {
        UINT values[kCount];
        for (UINT i = 0; i < kCount; ++i) {
            values[i] = i % periods[k];
        }
        inputs[k] = upload(device, values, sizeof values);
        if (inputs[k] == nullptr) {
            return 1;
        }
    }
    ID3D12Resource* output = make_buffer(device, UINT64{2} * kCount * 4, D3D12_HEAP_TYPE_DEFAULT,
                                         D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    D3D12_ROOT_PARAMETER compute_parameters[5];
    for (UINT k = 0; k < 4; ++k) {
        compute_parameters[k] = root_view(D3D12_ROOT_PARAMETER_TYPE_SRV, registers[k]);
    }
    compute_parameters[4] = root_view(D3D12_ROOT_PARAMETER_TYPE_UAV, 0);
    ID3D12RootSignature* compute_root = make_root_signature(device, compute_parameters, 5);
    D3D12_COMPUTE_PIPELINE_STATE_DESC compute_desc = {};
    compute_desc.pRootSignature = compute_root;
    compute_desc.CS = {kHighCS, kHighCSSize};
    ID3D12PipelineState* high = nullptr;
    CHECK(device->CreateComputePipelineState(&compute_desc, IID_PPV_ARGS(&high)));
    compute_desc.CS = {kLowCS, kLowCSSize};
    ID3D12PipelineState* low = nullptr;
    CHECK(device->CreateComputePipelineState(&compute_desc, IID_PPV_ARGS(&low)));

    // Graphics: corner positions at t20 for the vertex shader, colors at t14 for the pixel shader.
    const float corners[6] = {-1.0f, -1.0f, -1.0f, 3.0f, 3.0f, -1.0f};
    const float colors[8] = {1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f, 1.0f};
    ID3D12Resource* corner_buffer = upload(device, corners, sizeof corners);
    ID3D12Resource* color_buffer = upload(device, colors, sizeof colors);
    D3D12_ROOT_PARAMETER graphics_parameters[2] = {root_view(D3D12_ROOT_PARAMETER_TYPE_SRV, 14),
                                                   root_view(D3D12_ROOT_PARAMETER_TYPE_SRV, 20)};
    ID3D12RootSignature* graphics_root = make_root_signature(device, graphics_parameters, 2);
    D3D12_GRAPHICS_PIPELINE_STATE_DESC graphics_desc = {};
    graphics_desc.pRootSignature = graphics_root;
    graphics_desc.VS = {kHighVS, kHighVSSize};
    graphics_desc.PS = {kHighPS, kHighPSSize};
    graphics_desc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    graphics_desc.SampleMask = 0xFFFFFFFF;
    graphics_desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    graphics_desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    graphics_desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    graphics_desc.NumRenderTargets = 1;
    graphics_desc.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
    graphics_desc.SampleDesc.Count = 1;
    ID3D12PipelineState* draw = nullptr;
    CHECK(device->CreateGraphicsPipelineState(&graphics_desc, IID_PPV_ARGS(&draw)));

    D3D12_HEAP_PROPERTIES default_heap = {};
    default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC target_desc = {};
    target_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    target_desc.Width = kSide;
    target_desc.Height = kSide;
    target_desc.DepthOrArraySize = 1;
    target_desc.MipLevels = 1;
    target_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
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

    ID3D12Resource* numbers = make_buffer(device, UINT64{2} * kCount * 4, D3D12_HEAP_TYPE_READBACK,
                                          D3D12_RESOURCE_FLAG_NONE);
    ID3D12Resource* pixels = make_buffer(device, UINT64{kRowPitch} * kSide,
                                         D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_FLAG_NONE);

    ID3D12GraphicsCommandList* list = nullptr;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, high,
                                    IID_PPV_ARGS(&list)));
    list->SetComputeRootSignature(compute_root);
    for (UINT k = 0; k < 4; ++k) {
        list->SetComputeRootShaderResourceView(k, inputs[k]->GetGPUVirtualAddress());
    }
    list->SetComputeRootUnorderedAccessView(4, output->GetGPUVirtualAddress());
    list->Dispatch(kCount / 64, 1, 1);
    // The same bindings with the other shader, writing after the first results.
    list->SetPipelineState(low);
    list->SetComputeRootUnorderedAccessView(4, output->GetGPUVirtualAddress() + UINT64{kCount} * 4);
    list->Dispatch(kCount / 64, 1, 1);
    list->CopyBufferRegion(numbers, 0, output, 0, UINT64{2} * kCount * 4);

    list->SetPipelineState(draw);
    list->SetGraphicsRootSignature(graphics_root);
    list->SetGraphicsRootShaderResourceView(0, color_buffer->GetGPUVirtualAddress());
    list->SetGraphicsRootShaderResourceView(1, corner_buffer->GetGPUVirtualAddress());
    const D3D12_VIEWPORT viewport = {0.0f, 0.0f, kSide, kSide, 0.0f, 1.0f};
    const D3D12_RECT scissor = {0, 0, kSide, kSide};
    list->RSSetViewports(1, &viewport);
    list->RSSetScissorRects(1, &scissor);
    list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    const float black[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    list->ClearRenderTargetView(rtv, black, 0, nullptr);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    list->DrawInstanced(3, 1, 0, 0);
    D3D12_TEXTURE_COPY_LOCATION source = {};
    source.pResource = target;
    source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    D3D12_TEXTURE_COPY_LOCATION destination = {};
    destination.pResource = pixels;
    destination.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    destination.PlacedFootprint.Footprint = {DXGI_FORMAT_R8G8B8A8_UNORM, kSide, kSide, 1,
                                             kRowPitch};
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
    CHECK(numbers->Map(0, nullptr, &mapped));
    const auto* result = static_cast<const UINT*>(mapped);
    UINT wrong = 0;
    for (UINT i = 0; i < kCount; ++i) {
        wrong += result[i] != i % 11 + 100 * (i % 13) + 10000 * (i % 17) ? 1 : 0;
        wrong += result[kCount + i] != i % 10 + 100 * (i % 17) ? 1 : 0;
    }
    numbers->Unmap(0, nullptr);
    CHECK(pixels->Map(0, nullptr, &mapped));
    const auto* bytes = static_cast<const unsigned char*>(mapped);
    UINT off_color = 0;
    for (UINT y = 0; y < kSide; ++y) {
        for (UINT x = 0; x < kSide; ++x) {
            const unsigned char* pixel = bytes + size_t{y} * kRowPitch + size_t{x} * 4;
            off_color += pixel[0] != 0 || pixel[1] != 255 || pixel[2] != 0 ? 1 : 0;
        }
    }
    pixels->Unmap(0, nullptr);
    std::printf("highviews: %u of %u values and %u of %u pixels wrong\n", wrong, 2 * kCount,
                off_color, kSide * kSide);

    ME_CloseHandle(fence_event);
    fence->Release();
    list->Release();
    rtv_heap->Release();
    target->Release();
    pixels->Release();
    numbers->Release();
    output->Release();
    color_buffer->Release();
    corner_buffer->Release();
    for (ID3D12Resource* input : inputs) {
        input->Release();
    }
    draw->Release();
    low->Release();
    high->Release();
    graphics_root->Release();
    compute_root->Release();
    allocator->Release();
    queue->Release();
    device->Release();
    return wrong == 0 && off_color == 0 ? 0 : 1;
}
