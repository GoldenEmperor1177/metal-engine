// Geometry shader instancing ([instance(2)]), input with adjacency (lines as a list and a strip,
// triangles as a list and a strip) and a texture read with a sampler, streamed out to a buffer and
// checked.
#include <d3d12.h>
#include <dxgi1_4.h>
#include <metal_engine.h>

#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "gsextras_shaders.h"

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

D3D12_RESOURCE_DESC buffer_desc(UINT64 size) {
    D3D12_RESOURCE_DESC d = {};
    d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    d.Width = size;
    d.Height = 1;
    d.DepthOrArraySize = 1;
    d.MipLevels = 1;
    d.SampleDesc.Count = 1;
    d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    return d;
}

constexpr UINT kStride = 32; // position and info

struct Record {
    float position[4];
    float info[4];
};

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
    ID3D12Fence* fence = nullptr;
    CHECK(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
    HANDLE fence_event = ME_CreateEvent(FALSE, FALSE);
    UINT64 fence_value = 0;

    D3D12_DESCRIPTOR_RANGE srv_range = {};
    srv_range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    srv_range.NumDescriptors = 1;
    srv_range.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;
    D3D12_ROOT_PARAMETER table_parameter = {};
    table_parameter.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    table_parameter.DescriptorTable.NumDescriptorRanges = 1;
    table_parameter.DescriptorTable.pDescriptorRanges = &srv_range;
    table_parameter.ShaderVisibility = D3D12_SHADER_VISIBILITY_GEOMETRY;
    D3D12_STATIC_SAMPLER_DESC point_sampler = {};
    point_sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
    point_sampler.AddressU = point_sampler.AddressV = point_sampler.AddressW =
        D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    point_sampler.MaxLOD = D3D12_FLOAT32_MAX;
    point_sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_GEOMETRY;
    D3D12_ROOT_SIGNATURE_DESC root_desc = {};
    root_desc.NumParameters = 1;
    root_desc.pParameters = &table_parameter;
    root_desc.NumStaticSamplers = 1;
    root_desc.pStaticSamplers = &point_sampler;
    const UINT root_flags = 0x40; // stream output
    std::memcpy(&root_desc.Flags, &root_flags, sizeof(root_flags));
    ID3DBlob* blob = nullptr;
    CHECK(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, nullptr));
    ID3D12RootSignature* root = nullptr;
    CHECK(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                      IID_PPV_ARGS(&root)));
    blob->Release();

    D3D12_HEAP_PROPERTIES default_heap = {};
    default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_HEAP_PROPERTIES upload_heap = {};
    upload_heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_HEAP_PROPERTIES readback_heap = {};
    readback_heap.Type = D3D12_HEAP_TYPE_READBACK;
    constexpr UINT64 kTargetBytes = 1024;
    const D3D12_RESOURCE_DESC target_desc = buffer_desc(kTargetBytes);
    ID3D12Resource* target = nullptr;
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &target_desc,
                                          D3D12_RESOURCE_STATE_COMMON, nullptr,
                                          IID_PPV_ARGS(&target)));
    const D3D12_RESOURCE_DESC counter_desc = buffer_desc(8);
    ID3D12Resource* counter = nullptr;
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &counter_desc,
                                          D3D12_RESOURCE_STATE_COMMON, nullptr,
                                          IID_PPV_ARGS(&counter)));
    ID3D12Resource* zero = nullptr;
    CHECK(device->CreateCommittedResource(&upload_heap, D3D12_HEAP_FLAG_NONE, &counter_desc,
                                          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                          IID_PPV_ARGS(&zero)));
    void* mapped = nullptr;
    CHECK(zero->Map(0, nullptr, &mapped));
    std::memset(mapped, 0, 8);
    zero->Unmap(0, nullptr);
    // A 2 by 2 texture of 1 2 / 3 4, filled through an upload buffer.
    D3D12_RESOURCE_DESC texture_desc = {};
    texture_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    texture_desc.Width = 2;
    texture_desc.Height = 2;
    texture_desc.DepthOrArraySize = 1;
    texture_desc.MipLevels = 1;
    texture_desc.Format = DXGI_FORMAT_R32_FLOAT;
    texture_desc.SampleDesc.Count = 1;
    ID3D12Resource* texture = nullptr;
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &texture_desc,
                                          D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                          IID_PPV_ARGS(&texture)));
    const D3D12_RESOURCE_DESC texels_desc = buffer_desc(512);
    ID3D12Resource* texels = nullptr;
    CHECK(device->CreateCommittedResource(&upload_heap, D3D12_HEAP_FLAG_NONE, &texels_desc,
                                          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                          IID_PPV_ARGS(&texels)));
    CHECK(texels->Map(0, nullptr, &mapped));
    const float values[2][2] = {{1.0F, 2.0F}, {3.0F, 4.0F}};
    std::memset(mapped, 0, 512);
    std::memcpy(mapped, values[0], 8);
    std::memcpy(static_cast<unsigned char*>(mapped) + 256, values[1], 8);
    texels->Unmap(0, nullptr);
    D3D12_DESCRIPTOR_HEAP_DESC heap_desc = {};
    heap_desc.NumDescriptors = 1;
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    ID3D12DescriptorHeap* srv_heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&srv_heap)));
    D3D12_SHADER_RESOURCE_VIEW_DESC srv = {};
    srv.Format = DXGI_FORMAT_R32_FLOAT;
    srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv.Texture2D.MipLevels = 1;
    device->CreateShaderResourceView(texture, &srv, srv_heap->GetCPUDescriptorHandleForHeapStart());
    const D3D12_RESOURCE_DESC readback_desc = buffer_desc(kTargetBytes + 8);
    ID3D12Resource* readback = nullptr;
    CHECK(device->CreateCommittedResource(&readback_heap, D3D12_HEAP_FLAG_NONE, &readback_desc,
                                          D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                          IID_PPV_ARGS(&readback)));

    const D3D12_SO_DECLARATION_ENTRY declaration[2] = {{0, "SV_Position", 0, 0, 4, 0},
                                                       {0, "TEXCOORD", 0, 0, 4, 0}};
    const UINT strides[1] = {kStride};

    unsigned wrong = 0;
    auto check = [&](bool ok, const char* name, const char* what, unsigned a = 0) {
        if (!ok) {
            std::printf("gsextras: %s: %s (%u)\n", name, what, a);
            ++wrong;
        }
    };

    struct Case {
        const char* name;
        const unsigned char* gs;
        size_t gs_size;
        D3D12_PRIMITIVE_TOPOLOGY_TYPE type;
        D3D_PRIMITIVE_TOPOLOGY topology;
        UINT vertices;
        unsigned records;
        int kind; // 0 instances, 1 line list, 2 line strip, 3 triangle list, 4 texture
    };
    const Case cases[7] = {
        {"instances", kGsExtrasInst, kGsExtrasInstSize, D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT,
         D3D_PRIMITIVE_TOPOLOGY_POINTLIST, 3, 6, 0},
        {"adjacency list", kGsExtrasAdj, kGsExtrasAdjSize, D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE,
         D3D_PRIMITIVE_TOPOLOGY_LINELIST_ADJ, 8, 2, 1},
        {"adjacency strip", kGsExtrasAdj, kGsExtrasAdjSize, D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE,
         D3D_PRIMITIVE_TOPOLOGY_LINESTRIP_ADJ, 6, 3, 2},
        {"adjacency triangles", kGsExtrasTriAdj, kGsExtrasTriAdjSize,
         D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST_ADJ, 12, 4, 3},
        {"adjacency strip of 1 triangle", kGsExtrasTriAdj, kGsExtrasTriAdjSize,
         D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE, D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP_ADJ, 6, 2, 5},
        {"adjacency strip of 4 triangles", kGsExtrasTriAdj, kGsExtrasTriAdjSize,
         D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE, D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP_ADJ, 12, 8,
         5},
        {"texture and sampler", kGsExtrasTex, kGsExtrasTexSize, D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT,
         D3D_PRIMITIVE_TOPOLOGY_POINTLIST, 3, 3, 4},
    };
    for (const Case& test : cases) {
        D3D12_GRAPHICS_PIPELINE_STATE_DESC pso = {};
        pso.pRootSignature = root;
        pso.VS = {kGsExtrasVS, kGsExtrasVSSize};
        pso.GS = {test.gs, test.gs_size};
        pso.StreamOutput.pSODeclaration = declaration;
        pso.StreamOutput.NumEntries = 2;
        pso.StreamOutput.pBufferStrides = strides;
        pso.StreamOutput.NumStrides = 1;
        pso.StreamOutput.RasterizedStream = D3D12_SO_NO_RASTERIZED_STREAM;
        pso.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        pso.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        pso.SampleMask = UINT_MAX;
        pso.PrimitiveTopologyType = test.type;
        pso.SampleDesc.Count = 1;
        ID3D12PipelineState* pipeline = nullptr;
        CHECK(device->CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&pipeline)));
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
        if (test.kind == 4) {
            D3D12_TEXTURE_COPY_LOCATION to = {};
            to.pResource = texture;
            to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            D3D12_TEXTURE_COPY_LOCATION from = {};
            from.pResource = texels;
            from.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            from.PlacedFootprint.Footprint = {DXGI_FORMAT_R32_FLOAT, 2, 2, 1, 256};
            list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
            transition(texture, D3D12_RESOURCE_STATE_COPY_DEST,
                       D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        }
        transition(counter, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
        list->CopyBufferRegion(counter, 0, zero, 0, 8);
        transition(counter, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_STREAM_OUT);
        transition(target, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_STREAM_OUT);
        D3D12_STREAM_OUTPUT_BUFFER_VIEW view = {};
        view.BufferLocation = target->GetGPUVirtualAddress();
        view.SizeInBytes = kTargetBytes;
        view.BufferFilledSizeLocation = counter->GetGPUVirtualAddress();
        list->SetGraphicsRootSignature(root);
        ID3D12DescriptorHeap* heaps[] = {srv_heap};
        list->SetDescriptorHeaps(1, heaps);
        list->SetGraphicsRootDescriptorTable(0, srv_heap->GetGPUDescriptorHandleForHeapStart());
        list->SOSetTargets(0, 1, &view);
        list->IASetPrimitiveTopology(test.topology);
        list->DrawInstanced(test.vertices, 1, 0, 0);
        transition(target, D3D12_RESOURCE_STATE_STREAM_OUT, D3D12_RESOURCE_STATE_COPY_SOURCE);
        transition(counter, D3D12_RESOURCE_STATE_STREAM_OUT, D3D12_RESOURCE_STATE_COPY_SOURCE);
        list->CopyBufferRegion(readback, 0, target, 0, kTargetBytes);
        list->CopyBufferRegion(readback, kTargetBytes, counter, 0, 8);
        CHECK(list->Close());
        ID3D12CommandList* lists[] = {list};
        queue->ExecuteCommandLists(1, lists);
        CHECK(queue->Signal(fence, ++fence_value));
        if (fence->GetCompletedValue() < fence_value) {
            CHECK(fence->SetEventOnCompletion(fence_value, fence_event));
            ME_WaitForSingleObject(fence_event, ME_INFINITE);
        }
        const unsigned char* bytes = nullptr;
        CHECK(readback->Map(0, nullptr,
                            reinterpret_cast<void**>(const_cast<unsigned char**>(&bytes))));
        uint64_t filled = 0;
        std::memcpy(&filled, bytes + kTargetBytes, 8);
        check(filled == uint64_t{test.records} * kStride, test.name, "filled size",
              static_cast<unsigned>(filled));
        Record r[8] = {};
        std::memcpy(r, bytes, sizeof r);
        for (unsigned i = 0; i < test.records && i < 8; ++i) {
            float expected[4];
            if (test.kind == 4) {
                // The sampled texel at (0.75, 0.25) is 2, the loaded texel (1, 1) is 4.
                expected[0] = 2.0F;
                expected[1] = 4.0F;
                expected[2] = float(i);
                expected[3] = 0.0F;
            } else if (test.kind == 5) {
                // Table 2.4 of the OpenGL 3.2 specification, except that an odd triangle starts at
                // its lowest corner, as Direct3D 12 does on real hardware, with the vertices
                // counted from 1: the six values for triangle t are the corners and the vertices
                // across the edges, in the order corner, across, corner, across, ...
                const int n = static_cast<int>(test.records / 2);
                const int t = static_cast<int>(i >> 1);
                int p[3], a[3];
                const bool odd = (t & 1) != 0;
                const bool last = t == n - 1;
                if (n == 1) {
                    const int only_p[3] = {1, 3, 5}, only_a[3] = {2, 6, 4};
                    std::memcpy(p, only_p, sizeof p);
                    std::memcpy(a, only_a, sizeof a);
                } else if (t == 0) {
                    const int first_p[3] = {1, 3, 5}, first_a[3] = {2, 7, 4};
                    std::memcpy(p, first_p, sizeof p);
                    std::memcpy(a, first_a, sizeof a);
                } else {
                    p[0] = 2 * t + 1;
                    p[1] = odd ? 2 * t + 5 : 2 * t + 3;
                    p[2] = odd ? 2 * t + 3 : 2 * t + 5;
                    a[0] = odd ? 2 * t + 4 : 2 * t - 1;
                    a[1] = last ? 2 * t + 6 : 2 * t + 7;
                    a[2] = odd ? 2 * t - 1 : 2 * t + 4;
                }
                const int six[6] = {p[0], a[0], p[1], a[1], p[2], a[2]};
                const bool second = (i & 1) != 0;
                expected[0] = float(six[second ? 4 : 0] - 1);
                expected[1] = float(six[second ? 5 : 1] - 1);
                expected[2] = second ? 0.0F : float(six[2] - 1);
                expected[3] = second ? 0.0F : float(six[3] - 1);
            } else if (test.kind == 3) {
                // Two records for every triangle: its first four vertices, then the last two.
                const float base = float(6 * (i >> 1));
                const bool second = (i & 1) != 0;
                expected[0] = second ? base + 4 : base;
                expected[1] = second ? base + 5 : base + 1;
                expected[2] = second ? 0.0F : base + 2;
                expected[3] = second ? 0.0F : base + 3;
            } else if (test.kind == 0) {
                // Point i / 2, instance i % 2, and the primitive it belongs to.
                expected[0] = static_cast<float>(i >> 1);
                expected[1] = float(i % 2);
                expected[2] = static_cast<float>(i >> 1);
                expected[3] = 0.0F;
            } else {
                // A list takes vertices 4 * i to 4 * i + 3, a strip i to i + 3.
                const float first = test.kind == 1 ? float(4 * i) : float(i);
                expected[0] = first;
                expected[1] = first + 1;
                expected[2] = first + 2;
                expected[3] = first + 3;
            }
            for (unsigned c = 0; c < 4; ++c) {
                if (std::fabs(r[i].info[c] - expected[c]) >= 1e-5F) {
                    std::printf("gsextras: %s: record %u value %u is %g, expected %g\n", test.name,
                                i, c, static_cast<double>(r[i].info[c]),
                                static_cast<double>(expected[c]));
                    ++wrong;
                }
            }
        }
        std::printf("gsextras: %s: %llu bytes streamed\n", test.name,
                    static_cast<unsigned long long>(filled));
        readback->Unmap(0, nullptr);
        list->Release();
        pipeline->Release();
    }

    std::printf("gsextras: %u values wrong\n", wrong);
    ME_CloseHandle(fence_event);
    fence->Release();
    readback->Release();
    srv_heap->Release();
    texels->Release();
    texture->Release();
    zero->Release();
    counter->Release();
    target->Release();
    root->Release();
    allocator->Release();
    queue->Release();
    device->Release();
    return wrong == 0 ? 0 : 1;
}
