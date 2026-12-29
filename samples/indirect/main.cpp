// ExecuteIndirect: a dispatch whose size the GPU wrote, two of three draws as limited by a count
// the GPU wrote, and an indexed draw with a base vertex. The picture is four horizontal strips.
#include <d3d12.h>
#include <dxgi1_4.h>
#include <metal_engine.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#ifdef ME_DXBC
#include "indirect_dxbc_shaders.h"
#else
#include "indirect_shaders.h"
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
constexpr UINT kWork = 256;

struct Vertex {
    float x, y, shade;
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

    // Compute: two root UAVs. Graphics: nothing but the input assembler.
    D3D12_ROOT_PARAMETER uavs[2] = {};
    for (UINT i = 0; i < 2; ++i) {
        uavs[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
        uavs[i].Descriptor.ShaderRegister = i;
    }
    D3D12_ROOT_SIGNATURE_DESC root_desc = {};
    root_desc.NumParameters = 2;
    root_desc.pParameters = uavs;
    ID3DBlob* blob = nullptr;
    CHECK(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, nullptr));
    ID3D12RootSignature* compute_root = nullptr;
    CHECK(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                      IID_PPV_ARGS(&compute_root)));
    blob->Release();
    D3D12_ROOT_SIGNATURE_DESC draw_root_desc = {};
    draw_root_desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
    CHECK(D3D12SerializeRootSignature(&draw_root_desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob,
                                      nullptr));
    ID3D12RootSignature* draw_root = nullptr;
    CHECK(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                      IID_PPV_ARGS(&draw_root)));
    blob->Release();

    D3D12_COMPUTE_PIPELINE_STATE_DESC compute = {};
    compute.pRootSignature = compute_root;
    compute.CS = {kIndirectArgsCS, kIndirectArgsCSSize};
    ID3D12PipelineState* write_arguments = nullptr;
    CHECK(device->CreateComputePipelineState(&compute, IID_PPV_ARGS(&write_arguments)));
    compute.CS = {kIndirectWorkCS, kIndirectWorkCSSize};
    ID3D12PipelineState* work = nullptr;
    CHECK(device->CreateComputePipelineState(&compute, IID_PPV_ARGS(&work)));
    const D3D12_INPUT_ELEMENT_DESC layout[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,
         0},
        {"COLOR", 0, DXGI_FORMAT_R32_FLOAT, 0, 8, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0}};
    D3D12_GRAPHICS_PIPELINE_STATE_DESC graphics = {};
    graphics.InputLayout = {layout, 2};
    graphics.pRootSignature = draw_root;
    graphics.VS = {kIndirectVS, kIndirectVSSize};
    graphics.PS = {kIndirectPS, kIndirectPSSize};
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

    // Four strips, top to bottom, six vertices each.
    Vertex vertices[24];
    const float shades[4] = {0.25f, 0.5f, 1.0f, 0.75f};
    for (int strip = 0; strip < 4; ++strip) {
        const float top = 1.0f - 0.5f * static_cast<float>(strip);
        const float bottom = top - 0.5f;
        const float corners[6][2] = {{-1, top},    {1, top}, {-1, bottom},
                                     {-1, bottom}, {1, top}, {1, bottom}};
        for (int i = 0; i < 6; ++i) {
            vertices[static_cast<size_t>(strip) * 6 + static_cast<size_t>(i)] = {
                corners[i][0], corners[i][1], shades[strip]};
        }
    }
    // Indices 0 to 5 sit after six unused ones, to prove the start index is read.
    const uint16_t indices[12] = {0, 0, 0, 0, 0, 0, 0, 1, 2, 3, 4, 5};
    // Draw arguments, 32 bytes apart, which is more than they need.
    uint32_t draws[24] = {};
    const D3D12_DRAW_ARGUMENTS commands[3] = {{6, 1, 0, 0}, {6, 1, 6, 3}, {6, 1, 12, 0}};
    for (int i = 0; i < 3; ++i) {
        std::memcpy(&draws[static_cast<size_t>(i) * 8], &commands[i], sizeof commands[i]);
    }
    const D3D12_DRAW_INDEXED_ARGUMENTS indexed = {6, 1, 6, 18, 2};

    D3D12_HEAP_PROPERTIES default_heap = {};
    default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_HEAP_PROPERTIES upload_heap = {};
    upload_heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_HEAP_PROPERTIES readback_heap = {};
    readback_heap.Type = D3D12_HEAP_TYPE_READBACK;
    auto buffer = [&](const D3D12_HEAP_PROPERTIES& heap, UINT64 size, D3D12_RESOURCE_FLAGS flags,
                      ID3D12Resource** out) {
        const D3D12_RESOURCE_DESC d = buffer_desc(size, flags);
        // D3D12 wants upload resources in GENERIC_READ and readback ones in COPY_DEST.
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
    ID3D12Resource* vertex_buffer = nullptr;
    CHECK(upload(vertices, sizeof vertices, &vertex_buffer));
    ID3D12Resource* index_buffer = nullptr;
    CHECK(upload(indices, sizeof indices, &index_buffer));
    ID3D12Resource* draw_arguments = nullptr;
    CHECK(upload(draws, sizeof draws, &draw_arguments));
    ID3D12Resource* indexed_arguments = nullptr;
    CHECK(upload(&indexed, sizeof indexed, &indexed_arguments));
    // The indexed draw again, with the vertex and index buffer views in the command itself: the
    // command is a vertex buffer view, an index buffer view and the draw's arguments.
#pragma pack(push, 1)
    struct ViewCommand {
        D3D12_VERTEX_BUFFER_VIEW vertices;
        D3D12_INDEX_BUFFER_VIEW indices;
        D3D12_DRAW_INDEXED_ARGUMENTS draw;
    };
#pragma pack(pop)
    static_assert(sizeof(ViewCommand) == 52, "a command is 16 + 16 + 20 bytes");
    const ViewCommand view_command = {
        {vertex_buffer->GetGPUVirtualAddress(), sizeof vertices, sizeof(Vertex)},
        {index_buffer->GetGPUVirtualAddress(), sizeof indices, DXGI_FORMAT_R16_UINT},
        indexed};
    Vertex zeros[24] = {};
    ID3D12Resource* zero_vertices = nullptr;
    CHECK(upload(zeros, sizeof zeros, &zero_vertices));
    ID3D12Resource* view_arguments = nullptr;
    CHECK(upload(&view_command, sizeof view_command, &view_arguments));
    ID3D12Resource* arguments = nullptr;
    CHECK(buffer(default_heap, 16, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, &arguments));
    ID3D12Resource* output = nullptr;
    CHECK(buffer(default_heap, UINT64{kWork} * 4, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                 &output));
    const UINT64 picture_at = UINT64{kWork} * 4; // 1024, a multiple of 512
    // A second output, written by a dispatch whose command names it as a root unordered access
    // view.
    ID3D12Resource* second_output = nullptr;
    CHECK(buffer(default_heap, UINT64{kWork} * 4, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                 &second_output));
    const UINT64 second_at = picture_at + UINT64{kPitch} * kSize;
    ID3D12Resource* readback = nullptr;
    CHECK(
        buffer(readback_heap, second_at + UINT64{kWork} * 4, D3D12_RESOURCE_FLAG_NONE, &readback));
#pragma pack(push, 1)
    struct RootViewCommand {
        D3D12_GPU_VIRTUAL_ADDRESS view;
        D3D12_DISPATCH_ARGUMENTS dispatch;
    };
#pragma pack(pop)
    static_assert(sizeof(RootViewCommand) == 20, "an address and a dispatch");
    const RootViewCommand root_view_command = {second_output->GetGPUVirtualAddress(), {4, 1, 1}};
    ID3D12Resource* root_view_arguments = nullptr;
    CHECK(upload(&root_view_command, sizeof root_view_command, &root_view_arguments));
    ID3D12CommandSignature* root_view_signature = nullptr;
    {
        D3D12_INDIRECT_ARGUMENT_DESC parts[2] = {};
        parts[0].Type = D3D12_INDIRECT_ARGUMENT_TYPE_UNORDERED_ACCESS_VIEW;
        parts[0].UnorderedAccessView.RootParameterIndex = 1;
        parts[1].Type = D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH;
        D3D12_COMMAND_SIGNATURE_DESC d = {};
        d.ByteStride = sizeof(RootViewCommand);
        d.NumArgumentDescs = 2;
        d.pArgumentDescs = parts;
        CHECK(device->CreateCommandSignature(&d, compute_root, IID_PPV_ARGS(&root_view_signature)));
    }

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

    auto signature = [&](D3D12_INDIRECT_ARGUMENT_TYPE type, UINT stride,
                         ID3D12CommandSignature** out) {
        D3D12_INDIRECT_ARGUMENT_DESC argument = {};
        argument.Type = type;
        D3D12_COMMAND_SIGNATURE_DESC d = {};
        d.ByteStride = stride;
        d.NumArgumentDescs = 1;
        d.pArgumentDescs = &argument;
        return device->CreateCommandSignature(&d, nullptr, IID_PPV_ARGS(out));
    };
    ID3D12CommandSignature* dispatch_signature = nullptr;
    CHECK(signature(D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH, 12, &dispatch_signature));
    ID3D12CommandSignature* draw_signature = nullptr;
    CHECK(signature(D3D12_INDIRECT_ARGUMENT_TYPE_DRAW, 32, &draw_signature));
    ID3D12CommandSignature* indexed_signature = nullptr;
    CHECK(signature(D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED, 20, &indexed_signature));
    ID3D12CommandSignature* view_signature = nullptr;
    {
        D3D12_INDIRECT_ARGUMENT_DESC parts[3] = {};
        parts[0].Type = D3D12_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW;
        parts[0].VertexBuffer.Slot = 0;
        parts[1].Type = D3D12_INDIRECT_ARGUMENT_TYPE_INDEX_BUFFER_VIEW;
        parts[2].Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED;
        D3D12_COMMAND_SIGNATURE_DESC d = {};
        d.ByteStride = sizeof(ViewCommand);
        d.NumArgumentDescs = 3;
        d.pArgumentDescs = parts;
        CHECK(device->CreateCommandSignature(&d, nullptr, IID_PPV_ARGS(&view_signature)));
    }

    ID3D12GraphicsCommandList* list = nullptr;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, write_arguments,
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
    transition(arguments, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    transition(output, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    list->SetComputeRootSignature(compute_root);
    list->SetComputeRootUnorderedAccessView(0, arguments->GetGPUVirtualAddress());
    list->SetComputeRootUnorderedAccessView(1, output->GetGPUVirtualAddress());
    list->Dispatch(1, 1, 1);
    transition(arguments, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
               D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
    list->SetPipelineState(work);
    list->ExecuteIndirect(dispatch_signature, 1, arguments, 0, nullptr, 0);
    // The same work again into the second output, which the command names.
    transition(second_output, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    list->ExecuteIndirect(root_view_signature, 1, root_view_arguments, 0, nullptr, 0);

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
    const D3D12_VERTEX_BUFFER_VIEW vbv = {vertex_buffer->GetGPUVirtualAddress(), sizeof vertices,
                                          sizeof(Vertex)};
    list->IASetVertexBuffers(0, 1, &vbv);
    list->ExecuteIndirect(draw_signature, 3, draw_arguments, 0, arguments, 12);
    // The indexed draw takes its buffers from the command: the list has a buffer of zeros in the
    // slot, which would draw nothing if the command's view did not replace it.
    const D3D12_VERTEX_BUFFER_VIEW zero_view = {zero_vertices->GetGPUVirtualAddress(),
                                                sizeof vertices, sizeof(Vertex)};
    list->IASetVertexBuffers(0, 1, &zero_view);
    list->ExecuteIndirect(view_signature, 1, view_arguments, 0, nullptr, 0);

    transition(output, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    transition(target, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
    transition(second_output, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
               D3D12_RESOURCE_STATE_COPY_SOURCE);
    list->CopyBufferRegion(readback, second_at, second_output, 0, UINT64{kWork} * 4);
    list->CopyBufferRegion(readback, 0, output, 0, UINT64{kWork} * 4);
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
    UINT wrong_values = 0;
    for (UINT i = 0; i < kWork; ++i) {
        uint32_t v;
        std::memcpy(&v, bytes + size_t{i} * 4, 4);
        wrong_values += v == i * 5 + 2 ? 0 : 1;
        std::memcpy(&v, bytes + second_at + size_t{i} * 4, 4);
        wrong_values += v == i * 5 + 2 ? 0 : 1;
    }
    // Strips 0, 1 and 3 are drawn with their shade in red, and green and blue full when the vertex
    // and instance numbers start at zero. Strip 2 is the third draw, which the count left out.
    const int reds[4] = {64, 128, 0, 191};
    UINT wrong_pixels = 0;
    for (UINT y = 0; y < kSize; ++y) {
        for (UINT x = 0; x < kSize; ++x) {
            const unsigned char* p = bytes + picture_at + size_t{y} * kPitch + size_t{x} * 4;
            const UINT strip = y / 16;
            const int full = strip == 2 ? 0 : 255;
            const bool right = std::abs(p[0] - reds[strip]) <= 1 && p[1] == full && p[2] == full;
            wrong_pixels += right ? 0 : 1;
        }
    }
    std::printf("indirect: %u of %u values and %u of %u pixels wrong\n", wrong_values, kWork,
                wrong_pixels, kSize * kSize);
    for (UINT strip = 0; strip < 4; ++strip) {
        const unsigned char* p = bytes + picture_at + size_t{strip * 16 + 8} * kPitch + 128;
        std::printf("  strip %u: %u,%u,%u\n", strip, p[0], p[1], p[2]);
    }
    readback->Unmap(0, nullptr);

    ME_CloseHandle(fence_event);
    fence->Release();
    list->Release();
    indexed_signature->Release();
    view_signature->Release();
    view_arguments->Release();
    root_view_signature->Release();
    root_view_arguments->Release();
    second_output->Release();
    zero_vertices->Release();
    draw_signature->Release();
    dispatch_signature->Release();
    rtv_heap->Release();
    target->Release();
    readback->Release();
    output->Release();
    arguments->Release();
    indexed_arguments->Release();
    draw_arguments->Release();
    index_buffer->Release();
    vertex_buffer->Release();
    draw->Release();
    work->Release();
    write_arguments->Release();
    draw_root->Release();
    compute_root->Release();
    allocator->Release();
    queue->Release();
    device->Release();
    return wrong_values == 0 && wrong_pixels == 0 ? 0 : 1;
}
