// ExecuteIndirect with commands that set root arguments first: a constant buffer view and root
// constants, then a dispatch or a draw. Four commands run out of a count of three. The dispatch
// writes numbers into a buffer and the draw paints strips, and both are checked.
#include <d3d12.h>
#include <dxgi1_4.h>
#include <metal_engine.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#ifdef ME_DXBC
#include "indirectroot_dxbc_shaders.h"
#else
#include "indirectroot_shaders.h"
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
constexpr UINT kPitch = kSize * 4;
constexpr UINT kCommands = 4;
constexpr UINT kRun = 3; // the count the GPU holds
constexpr UINT64 kOutputBytes = UINT64{kCommands} * 4;

// What a constant buffer holds: where the strip is, and a number.
struct Place {
    float top, bottom;
    uint32_t seed;
    uint32_t unused;
};

// A dispatch command: the buffer view, two root constants, the dispatch.
struct DispatchCommand {
    uint64_t place;
    uint32_t add, index;
    uint32_t x, y, z;
    uint32_t padding;
};

// A draw command: the buffer view, two root constants, the draw.
struct DrawCommand {
    uint64_t place;
    uint32_t red, green;
    uint32_t vertices, instances, first_vertex, first_instance;
};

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

    // Both root signatures: the constant buffer view, a block of root constants, and for the
    // dispatch a root unordered access view. The draw's view is for the vertex shader only and its
    // constants for the pixel shader only.
    D3D12_ROOT_PARAMETER compute_params[3] = {};
    compute_params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    compute_params[0].Descriptor.ShaderRegister = 0;
    compute_params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    compute_params[1].Constants.ShaderRegister = 1;
    compute_params[1].Constants.Num32BitValues = 3;
    compute_params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    compute_params[2].Descriptor.ShaderRegister = 0;
    D3D12_ROOT_SIGNATURE_DESC root_desc = {};
    root_desc.NumParameters = 3;
    root_desc.pParameters = compute_params;
    ID3DBlob* blob = nullptr;
    CHECK(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, nullptr));
    ID3D12RootSignature* compute_root = nullptr;
    CHECK(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                      IID_PPV_ARGS(&compute_root)));
    blob->Release();
    D3D12_ROOT_PARAMETER draw_params[2] = {};
    draw_params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    draw_params[0].Descriptor.ShaderRegister = 0;
    draw_params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
    draw_params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    draw_params[1].Constants.ShaderRegister = 1;
    draw_params[1].Constants.Num32BitValues = 3;
    draw_params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    root_desc.NumParameters = 2;
    root_desc.pParameters = draw_params;
    CHECK(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, nullptr));
    ID3D12RootSignature* draw_root = nullptr;
    CHECK(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                      IID_PPV_ARGS(&draw_root)));
    blob->Release();

    D3D12_COMPUTE_PIPELINE_STATE_DESC compute = {};
    compute.pRootSignature = compute_root;
    compute.CS = {kRootCS, kRootCSSize};
    ID3D12PipelineState* work = nullptr;
    CHECK(device->CreateComputePipelineState(&compute, IID_PPV_ARGS(&work)));
    D3D12_GRAPHICS_PIPELINE_STATE_DESC graphics = {};
    graphics.pRootSignature = draw_root;
    graphics.VS = {kRootVS, kRootVSSize};
    graphics.PS = {kRootPS, kRootPSSize};
    graphics.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    graphics.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    graphics.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    graphics.SampleMask = UINT_MAX;
    graphics.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    graphics.NumRenderTargets = 1;
    graphics.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
    graphics.SampleDesc.Count = 1;
    ID3D12PipelineState* draw = nullptr;
    CHECK(device->CreateGraphicsPipelineState(&graphics, IID_PPV_ARGS(&draw)));

    D3D12_HEAP_PROPERTIES default_heap = {};
    default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_HEAP_PROPERTIES upload_heap = {};
    upload_heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_HEAP_PROPERTIES readback_heap = {};
    readback_heap.Type = D3D12_HEAP_TYPE_READBACK;
    auto buffer = [&](const D3D12_HEAP_PROPERTIES& heap, UINT64 size, D3D12_RESOURCE_FLAGS flags,
                      ID3D12Resource** out) {
        const D3D12_RESOURCE_DESC d = buffer_desc(size, flags);
        const D3D12_RESOURCE_STATES state =
            heap.Type == D3D12_HEAP_TYPE_UPLOAD     ? D3D12_RESOURCE_STATE_GENERIC_READ
            : heap.Type == D3D12_HEAP_TYPE_READBACK ? D3D12_RESOURCE_STATE_COPY_DEST
                                                    : D3D12_RESOURCE_STATE_COMMON;
        return device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, state, nullptr,
                                               IID_PPV_ARGS(out));
    };
    auto upload = [&](const void* data, UINT64 size, ID3D12Resource** out) {
        HRESULT hr = buffer(upload_heap, size, D3D12_RESOURCE_FLAG_NONE, out);
        void* mapped = nullptr;
        if (SUCCEEDED(hr)) {
            hr = (*out)->Map(0, nullptr, &mapped);
        }
        if (SUCCEEDED(hr)) {
            std::memcpy(mapped, data, size);
            (*out)->Unmap(0, nullptr);
        }
        return hr;
    };

    // Constant buffers: a place per command, 256 bytes apart. Another buffer first, so that the
    // addresses do not start at the lowest one.
    ID3D12Resource* spacer = nullptr;
    CHECK(buffer(default_heap, 4096, D3D12_RESOURCE_FLAG_NONE, &spacer));
    uint8_t places[kCommands * 256] = {};
    for (UINT i = 0; i < kCommands; ++i) {
        const Place place = {1.0f - 0.5f * static_cast<float>(i),
                             0.5f - 0.5f * static_cast<float>(i), 10 + i, 0};
        std::memcpy(places + size_t{i} * 256, &place, sizeof place);
    }
    ID3D12Resource* places_buffer = nullptr;
    CHECK(upload(places, sizeof places, &places_buffer));
    const D3D12_GPU_VIRTUAL_ADDRESS places_at = places_buffer->GetGPUVirtualAddress();

    DispatchCommand dispatches[kCommands] = {};
    DrawCommand draws[kCommands] = {};
    for (UINT i = 0; i < kCommands; ++i) {
        dispatches[i] = {places_at + UINT64{i} * 256, 5 * i, i, 1, 1, 1, 0};
        draws[i] = {places_at + UINT64{i} * 256, 30 * (i + 1), 240 - 40 * i, 6, 1, 0, 0};
    }
    ID3D12Resource* dispatch_commands = nullptr;
    CHECK(upload(dispatches, sizeof dispatches, &dispatch_commands));
    ID3D12Resource* draw_commands = nullptr;
    CHECK(upload(draws, sizeof draws, &draw_commands));
    const uint32_t count = kRun;
    ID3D12Resource* count_buffer = nullptr;
    CHECK(upload(&count, sizeof count, &count_buffer));
    const uint32_t zeros[kCommands] = {};
    ID3D12Resource* zero_buffer = nullptr;
    CHECK(upload(zeros, sizeof zeros, &zero_buffer));
    ID3D12Resource* output = nullptr;
    CHECK(buffer(default_heap, kOutputBytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, &output));
    const UINT64 picture_at = 512;
    ID3D12Resource* readback = nullptr;
    CHECK(buffer(readback_heap, picture_at + UINT64{kPitch} * kSize, D3D12_RESOURCE_FLAG_NONE,
                 &readback));

    D3D12_RESOURCE_DESC target_desc = {};
    target_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    target_desc.Width = kSize;
    target_desc.Height = kSize;
    target_desc.DepthOrArraySize = 1;
    target_desc.MipLevels = 1;
    target_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    target_desc.SampleDesc.Count = 1;
    target_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    ID3D12Resource* target = nullptr;
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &target_desc,
                                          D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr,
                                          IID_PPV_ARGS(&target)));
    D3D12_DESCRIPTOR_HEAP_DESC heap_desc = {};
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    heap_desc.NumDescriptors = 1;
    ID3D12DescriptorHeap* rtv_heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&rtv_heap)));
    const D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtv_heap->GetCPUDescriptorHandleForHeapStart();
    device->CreateRenderTargetView(target, nullptr, rtv);

    // The dispatch command sets the view, then the last two of the block's three constants (the
    // first keeps the value the list gave it), then dispatches.
    D3D12_INDIRECT_ARGUMENT_DESC dispatch_arguments[3] = {};
    dispatch_arguments[0].Type = D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT_BUFFER_VIEW;
    dispatch_arguments[0].ConstantBufferView.RootParameterIndex = 0;
    dispatch_arguments[1].Type = D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT;
    dispatch_arguments[1].Constant.RootParameterIndex = 1;
    dispatch_arguments[1].Constant.DestOffsetIn32BitValues = 1;
    dispatch_arguments[1].Constant.Num32BitValuesToSet = 2;
    dispatch_arguments[2].Type = D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH;
    D3D12_COMMAND_SIGNATURE_DESC signature_desc = {};
    signature_desc.ByteStride = sizeof(DispatchCommand);
    signature_desc.NumArgumentDescs = 3;
    signature_desc.pArgumentDescs = dispatch_arguments;
    ID3D12CommandSignature* dispatch_signature = nullptr;
    CHECK(device->CreateCommandSignature(&signature_desc, compute_root,
                                         IID_PPV_ARGS(&dispatch_signature)));
    // The draw command sets the view and the first two constants of its block, then draws.
    D3D12_INDIRECT_ARGUMENT_DESC draw_arguments[3] = {};
    draw_arguments[0].Type = D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT_BUFFER_VIEW;
    draw_arguments[0].ConstantBufferView.RootParameterIndex = 0;
    draw_arguments[1].Type = D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT;
    draw_arguments[1].Constant.RootParameterIndex = 1;
    draw_arguments[1].Constant.DestOffsetIn32BitValues = 0;
    draw_arguments[1].Constant.Num32BitValuesToSet = 2;
    draw_arguments[2].Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW;
    signature_desc.ByteStride = sizeof(DrawCommand);
    signature_desc.pArgumentDescs = draw_arguments;
    ID3D12CommandSignature* draw_signature = nullptr;
    CHECK(
        device->CreateCommandSignature(&signature_desc, draw_root, IID_PPV_ARGS(&draw_signature)));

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
    transition(output, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    list->CopyBufferRegion(output, 0, zero_buffer, 0, kOutputBytes);
    transition(output, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

    list->SetComputeRootSignature(compute_root);
    list->SetPipelineState(work);
    list->SetComputeRootUnorderedAccessView(2, output->GetGPUVirtualAddress());
    const uint32_t base = 5000;
    list->SetComputeRoot32BitConstants(1, 1, &base, 0);
    list->ExecuteIndirect(dispatch_signature, kCommands, dispatch_commands, 0, count_buffer, 0);

    const float black[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    list->ClearRenderTargetView(rtv, black, 0, nullptr);
    const D3D12_VIEWPORT viewport = {0, 0, kSize, kSize, 0, 1};
    const D3D12_RECT scissor = {0, 0, kSize, kSize};
    list->RSSetViewports(1, &viewport);
    list->RSSetScissorRects(1, &scissor);
    list->SetPipelineState(draw);
    list->SetGraphicsRootSignature(draw_root);
    list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    list->ExecuteIndirect(draw_signature, kCommands, draw_commands, 0, count_buffer, 0);

    transition(output, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    transition(target, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
    list->CopyBufferRegion(readback, 0, output, 0, kOutputBytes);
    D3D12_TEXTURE_COPY_LOCATION destination = {};
    destination.pResource = readback;
    destination.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    destination.PlacedFootprint.Offset = picture_at;
    destination.PlacedFootprint.Footprint = {DXGI_FORMAT_R8G8B8A8_UNORM, kSize, kSize, 1, kPitch};
    D3D12_TEXTURE_COPY_LOCATION source = {};
    source.pResource = target;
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
    // Command i writes base + seed * 1000 + add at index i; the fourth is past the count.
    UINT wrong_values = 0;
    for (UINT i = 0; i < kCommands; ++i) {
        uint32_t v;
        std::memcpy(&v, bytes + size_t{i} * 4, 4);
        const uint32_t expected = i < kRun ? 5000 + (10 + i) * 1000 + 5 * i : 0;
        if (v != expected) {
            ++wrong_values;
            std::fprintf(stderr, "  value %u is %u, not %u\n", i, v, expected);
        }
    }
    // Strip i is painted red 30 (i + 1), green 240 - 40 i, blue 128, but the fourth is left black.
    UINT wrong_pixels = 0;
    for (UINT y = 0; y < kSize; ++y) {
        for (UINT x = 0; x < kSize; ++x) {
            const unsigned char* p = bytes + picture_at + size_t{y} * kPitch + size_t{x} * 4;
            const UINT strip = y / 16;
            const int red = strip < kRun ? static_cast<int>(30 * (strip + 1)) : 0;
            const int green = strip < kRun ? static_cast<int>(240 - 40 * strip) : 0;
            const int blue = strip < kRun ? 128 : 0;
            const bool right = std::abs(p[0] - red) <= 1 && std::abs(p[1] - green) <= 1 &&
                               std::abs(p[2] - blue) <= 1;
            wrong_pixels += right ? 0 : 1;
        }
    }
    std::printf("indirectroot: %u of %u values and %u of %u pixels wrong\n", wrong_values,
                kCommands, wrong_pixels, kSize * kSize);
    for (UINT strip = 0; strip < 4; ++strip) {
        const unsigned char* p = bytes + picture_at + size_t{strip * 16 + 8} * kPitch + 128;
        std::printf("  strip %u: %u,%u,%u\n", strip, p[0], p[1], p[2]);
    }
    readback->Unmap(0, nullptr);

    ME_CloseHandle(fence_event);
    fence->Release();
    list->Release();
    draw_signature->Release();
    dispatch_signature->Release();
    rtv_heap->Release();
    target->Release();
    readback->Release();
    output->Release();
    zero_buffer->Release();
    count_buffer->Release();
    draw_commands->Release();
    dispatch_commands->Release();
    places_buffer->Release();
    spacer->Release();
    draw->Release();
    work->Release();
    draw_root->Release();
    compute_root->Release();
    allocator->Release();
    queue->Release();
    device->Release();
    return wrong_values == 0 && wrong_pixels == 0 ? 0 : 1;
}
