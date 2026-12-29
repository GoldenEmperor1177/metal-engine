// Stream output from a domain shader: tessellated triangle and quad patches written to a buffer,
// and drawn as well. The domain shader gives out its domain location, so every position can be
// checked against it, and the triangles against the area of the patch.
#include <d3d12.h>
#include <dxgi1_4.h>
#include <metal_engine.h>

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "tessstream_shaders.h"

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

constexpr UINT kTargetSize = 64;
constexpr UINT kStride = 36; // position, location and scale, patch

// One vertex as the buffer holds it.
struct Vertex {
    float position[4];
    float location[3];
    float scale;
    uint32_t patch;
};
static_assert(sizeof(Vertex) == kStride, "the declaration below has this stride");

// What a case expects: the patches the draw has, the triangles each makes, and the area.
struct Expected {
    const char* name;
    unsigned patches;
    unsigned triangles_per_patch;
    float area; // of one patch, in clip space
    float scale;
    int kind;     // 0 triangle patches, 1 quad patches, 2 isolines, 3 triangle patches as points
    unsigned vpp; // vertices of a primitive: 3, 2 for a line, 1 for a point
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

    D3D12_ROOT_SIGNATURE_DESC root_desc = {};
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

    // The vertices the domain shader makes, how many bytes the buffer says it holds, the picture,
    // and a zero to start the count from.
    constexpr UINT64 kTargetBytes = 8192;
    ID3D12Resource* target = nullptr;
    const D3D12_RESOURCE_DESC target_desc = buffer_desc(kTargetBytes);
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &target_desc,
                                          D3D12_RESOURCE_STATE_COMMON, nullptr,
                                          IID_PPV_ARGS(&target)));
    ID3D12Resource* counter = nullptr;
    const D3D12_RESOURCE_DESC counter_desc = buffer_desc(8);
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
    // Two values for predication: with "not equal to zero", a draw is skipped under 1 and made
    // under 0.
    ID3D12Resource* predicate = nullptr;
    const D3D12_RESOURCE_DESC predicate_desc = buffer_desc(16);
    CHECK(device->CreateCommittedResource(&upload_heap, D3D12_HEAP_FLAG_NONE, &predicate_desc,
                                          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                          IID_PPV_ARGS(&predicate)));
    CHECK(predicate->Map(0, nullptr, &mapped));
    const unsigned long long predicate_values[2] = {1, 0};
    std::memcpy(mapped, predicate_values, sizeof(predicate_values));
    predicate->Unmap(0, nullptr);
    D3D12_RESOURCE_DESC picture_desc = {};
    picture_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    picture_desc.Width = kTargetSize;
    picture_desc.Height = kTargetSize;
    picture_desc.DepthOrArraySize = 1;
    picture_desc.MipLevels = 1;
    picture_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    picture_desc.SampleDesc.Count = 1;
    picture_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    D3D12_CLEAR_VALUE clear = {};
    clear.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    ID3D12Resource* picture = nullptr;
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &picture_desc,
                                          D3D12_RESOURCE_STATE_RENDER_TARGET, &clear,
                                          IID_PPV_ARGS(&picture)));
    D3D12_DESCRIPTOR_HEAP_DESC heap_desc = {};
    heap_desc.NumDescriptors = 1;
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    ID3D12DescriptorHeap* rtv_heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&rtv_heap)));
    const D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtv_heap->GetCPUDescriptorHandleForHeapStart();
    device->CreateRenderTargetView(picture, nullptr, rtv);
    const D3D12_RESOURCE_DESC readback_desc =
        buffer_desc(kTargetBytes + 512 + UINT64{kTargetSize} * 256);
    ID3D12Resource* readback = nullptr;
    CHECK(device->CreateCommittedResource(&readback_heap, D3D12_HEAP_FLAG_NONE, &readback_desc,
                                          D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                          IID_PPV_ARGS(&readback)));

    const D3D12_SO_DECLARATION_ENTRY declaration[3] = {
        {0, "SV_Position", 0, 0, 4, 0}, {0, "TEXCOORD", 0, 0, 4, 0}, {0, "TEXCOORD", 1, 0, 1, 0}};
    const UINT strides[1] = {kStride};

    unsigned wrong = 0;
    auto check = [&](bool ok, const char* name, const char* what, unsigned a = 0) {
        if (!ok) {
            std::printf("tessstream: %s: %s (%u)\n", name, what, a);
            ++wrong;
        }
    };

    struct Case {
        Expected expected;
        const unsigned char* vs;
        size_t vs_size;
        const unsigned char* hs;
        size_t hs_size;
        const unsigned char* ds;
        size_t ds_size;
        D3D_PRIMITIVE_TOPOLOGY topology;
        UINT vertices;
    };
    // Integer factors of 3 on the three edges and inside make a ring of nine points with a
    // triangle inside, thirteen triangles. The quad has edges of 2, 3, 4 and 5 and inside factors
    // of 4 and 2.
    const Case cases[5] = {
        {{"triangle", 2, 13, 0.03125F, 1.0F, 0, 3},
         kTessStreamVS,
         kTessStreamVSSize,
         kTessStreamHS,
         kTessStreamHSSize,
         kTessStreamDS,
         kTessStreamDSSize,
         D3D_PRIMITIVE_TOPOLOGY_3_CONTROL_POINT_PATCHLIST,
         6},
        {{"quad", 2, 0, 0.03125F, 402.0F, 1, 3},
         kTessStreamQuadVS,
         kTessStreamQuadVSSize,
         kTessStreamQuadHS,
         kTessStreamQuadHSSize,
         kTessStreamQuadDS,
         kTessStreamQuadDSSize,
         D3D_PRIMITIVE_TOPOLOGY_4_CONTROL_POINT_PATCHLIST,
         8},
        // Three lines of four segments in each of two patches.
        {{"isolines", 2, 12, 0.0F, 1.0F, 2, 2},
         kTessStreamIsoVS,
         kTessStreamIsoVSSize,
         kTessStreamIsoHS,
         kTessStreamIsoHSSize,
         kTessStreamIsoDS,
         kTessStreamIsoDSSize,
         D3D_PRIMITIVE_TOPOLOGY_2_CONTROL_POINT_PATCHLIST,
         4},
        // The triangle patches again, with SV_Position in their control points.
        {{"positions", 2, 13, 0.03125F, 1.0F, 0, 3},
         kTessStreamPosVS,
         kTessStreamPosVSSize,
         kTessStreamPosHS,
         kTessStreamPosHSSize,
         kTessStreamPosDS,
         kTessStreamPosDSSize,
         D3D_PRIMITIVE_TOPOLOGY_3_CONTROL_POINT_PATCHLIST,
         6},
        // Factors of 2 make seven points in each patch.
        {{"points", 2, 7, 0.0F, 1.0F, 3, 1},
         kTessStreamVS,
         kTessStreamVSSize,
         kTessStreamPointHS,
         kTessStreamPointHSSize,
         kTessStreamDS,
         kTessStreamDSSize,
         D3D_PRIMITIVE_TOPOLOGY_3_CONTROL_POINT_PATCHLIST,
         6},
    };

    for (const Case& test : cases) {
        unsigned lit_in_either = 0;
        // Drawn with clockwise as the front, with counterclockwise as the front, and not drawn:
        // only streamed out, with no pixel shader and no target. Then not drawn under a
        // predicate that skips the draw, and under one that lets it through. A set of points
        // cannot be drawn: Metal has no point output.
        const int kind = test.expected.kind;
        for (int mode = 0; mode < 5; ++mode) {
            if ((kind == 3 && mode < 2) || (kind == 2 && mode == 1)) {
                continue;
            }
            const bool skipped = mode == 3;
            const bool front_ccw = mode == 1;
            const bool drawn = mode < 2;
            D3D12_GRAPHICS_PIPELINE_STATE_DESC pso_desc = {};
            pso_desc.pRootSignature = root;
            pso_desc.VS = {test.vs, test.vs_size};
            pso_desc.HS = {test.hs, test.hs_size};
            pso_desc.DS = {test.ds, test.ds_size};
            if (drawn) {
                pso_desc.PS = {kTessStreamPS, kTessStreamPSSize};
            }
            pso_desc.StreamOutput.pSODeclaration = declaration;
            pso_desc.StreamOutput.NumEntries = 3;
            pso_desc.StreamOutput.pBufferStrides = strides;
            pso_desc.StreamOutput.NumStrides = 1;
            pso_desc.StreamOutput.RasterizedStream = drawn ? 0 : D3D12_SO_NO_RASTERIZED_STREAM;
            pso_desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
            pso_desc.RasterizerState.CullMode = D3D12_CULL_MODE_BACK;
            pso_desc.RasterizerState.FrontCounterClockwise = front_ccw;
            pso_desc.RasterizerState.DepthClipEnable = TRUE;
            pso_desc.BlendState.RenderTarget[0].RenderTargetWriteMask =
                D3D12_COLOR_WRITE_ENABLE_ALL;
            pso_desc.SampleMask = UINT_MAX;
            pso_desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_PATCH;
            pso_desc.NumRenderTargets = drawn ? 1 : 0;
            pso_desc.RTVFormats[0] = drawn ? DXGI_FORMAT_R8G8B8A8_UNORM : DXGI_FORMAT_UNKNOWN;
            pso_desc.SampleDesc.Count = 1;
            ID3D12PipelineState* pipeline = nullptr;
            CHECK(device->CreateGraphicsPipelineState(&pso_desc, IID_PPV_ARGS(&pipeline)));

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
            transition(counter, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
            list->CopyBufferRegion(counter, 0, zero, 0, 8);
            transition(counter, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_STREAM_OUT);
            transition(target, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_STREAM_OUT);
            D3D12_STREAM_OUTPUT_BUFFER_VIEW view = {};
            view.BufferLocation = target->GetGPUVirtualAddress();
            view.SizeInBytes = kTargetBytes;
            view.BufferFilledSizeLocation = counter->GetGPUVirtualAddress();
            const float clear_color[4] = {0, 0, 0, 0};
            list->ClearRenderTargetView(rtv, clear_color, 0, nullptr);
            list->SetGraphicsRootSignature(root);
            list->SOSetTargets(0, 1, &view);
            if (mode >= 3) {
                list->SetPredication(predicate, skipped ? 0 : 8,
                                     D3D12_PREDICATION_OP_NOT_EQUAL_ZERO);
            }
            if (drawn) {
                list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
            }
            const D3D12_VIEWPORT viewport = {0, 0, float(kTargetSize), float(kTargetSize), 0, 1};
            const D3D12_RECT scissor = {0, 0, LONG(kTargetSize), LONG(kTargetSize)};
            list->RSSetViewports(1, &viewport);
            list->RSSetScissorRects(1, &scissor);
            list->IASetPrimitiveTopology(test.topology);
            list->DrawInstanced(test.vertices, 1, 0, 0);
            if (mode >= 3) {
                list->SetPredication(nullptr, 0, D3D12_PREDICATION_OP_EQUAL_ZERO);
            }
            transition(target, D3D12_RESOURCE_STATE_STREAM_OUT, D3D12_RESOURCE_STATE_COPY_SOURCE);
            transition(counter, D3D12_RESOURCE_STATE_STREAM_OUT, D3D12_RESOURCE_STATE_COPY_SOURCE);
            transition(picture, D3D12_RESOURCE_STATE_RENDER_TARGET,
                       D3D12_RESOURCE_STATE_COPY_SOURCE);
            list->CopyBufferRegion(readback, 0, target, 0, kTargetBytes);
            list->CopyBufferRegion(readback, kTargetBytes, counter, 0, 8);
            D3D12_TEXTURE_COPY_LOCATION destination = {};
            destination.pResource = readback;
            destination.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            destination.PlacedFootprint.Offset = kTargetBytes + 512;
            destination.PlacedFootprint.Footprint = {DXGI_FORMAT_R8G8B8A8_UNORM, kTargetSize,
                                                     kTargetSize, 1, kTargetSize * 4};
            D3D12_TEXTURE_COPY_LOCATION source = {};
            source.pResource = picture;
            source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            list->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
            transition(picture, D3D12_RESOURCE_STATE_COPY_SOURCE,
                       D3D12_RESOURCE_STATE_RENDER_TARGET);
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
            const char* name = test.expected.name;
            const unsigned vpp = test.expected.vpp;
            const uint64_t primitive_bytes = uint64_t{kStride} * vpp;
            if (skipped) {
                check(filled == 0, name, "a skipped draw streamed out",
                      static_cast<unsigned>(filled));
                readback->Unmap(0, nullptr);
                list->Release();
                pipeline->Release();
                continue;
            }
            check(filled % primitive_bytes == 0 && filled > 0 && filled <= kTargetBytes, name,
                  "the filled size is not whole primitives", static_cast<unsigned>(filled));
            const unsigned triangles = static_cast<unsigned>(filled / primitive_bytes);
            const unsigned patches = test.expected.patches;
            if (kind == 0 || kind == 2 || kind == 3) {
                check(triangles == patches * test.expected.triangles_per_patch, name,
                      "primitive count", triangles);
            } else {
                // The same for both patches, and the factors give what Direct3D says: the outer
                // ring has 2 + 3 + 4 + 5 = 14 points, the inside a column of one point.
                check(triangles % patches == 0 && triangles > 0, name, "triangle count", triangles);
            }
            const unsigned per_patch = std::max(1U, triangles / patches);

            std::vector<Vertex> vertices(size_t{triangles} * vpp);
            std::memcpy(vertices.data(), bytes, vertices.size() * sizeof(Vertex));
            double signed_area[2] = {0, 0};
            double covered[2] = {0, 0};
            unsigned negative = 0;
            unsigned positive = 0;
            for (unsigned t = 0; t < triangles; ++t) {
                const unsigned patch = std::min(1U, t / per_patch);
                for (unsigned k = 0; k < vpp; ++k) {
                    const size_t at = size_t{t} * vpp + k;
                    const Vertex& v = vertices[at];
                    check(v.patch == patch, name, "patch number", static_cast<unsigned>(at));
                    check(std::fabs(v.scale - test.expected.scale) < 1e-4F, name, "patch value",
                          static_cast<unsigned>(at));
                    // The position is the patch's corners blended by the location.
                    float x, y;
                    if (kind == 0 || kind == 3) {
                        const float u = v.location[0], vv = v.location[1], w = v.location[2];
                        check(std::fabs(u + vv + w - 1.0F) < 1e-5F && u > -1e-6F && vv > -1e-6F &&
                                  w > -1e-6F,
                              name, "location", static_cast<unsigned>(at));
                        const float px = 0.5F * vv + 0.25F * w + float(patch);
                        const float py = 0.5F * w;
                        x = px * 0.5F - 0.75F;
                        y = py * 0.5F;
                    } else if (kind == 1) {
                        const float u = v.location[0], vv = v.location[1];
                        check(u > -1e-6F && u < 1.000001F && vv > -1e-6F && vv < 1.000001F, name,
                              "location", static_cast<unsigned>(at));
                        x = u * 0.25F + 0.5F * float(patch) - 0.75F;
                        y = vv * 0.125F;
                    } else {
                        const float u = v.location[0], vv = v.location[1];
                        // Lines at v of 0, 1/3 and 2/3, with a point every quarter along u. The
                        // tessellator keeps a coordinate in fixed point, so a third is only as
                        // close as 1e-4.
                        check(std::fabs(u * 4.0F - std::round(u * 4.0F)) < 1e-5F &&
                                  std::fabs(vv * 3.0F - std::round(vv * 3.0F)) < 1e-4F &&
                                  vv < 0.99F,
                              name, "location", static_cast<unsigned>(at));
                        x = 0.5F * u + float(patch) - 0.75F;
                        y = vv * 0.4F;
                    }
                    check(std::fabs(v.position[0] - x) < 1e-5F &&
                              std::fabs(v.position[1] - y) < 1e-5F && v.position[2] == 0.0F &&
                              v.position[3] == 1.0F,
                          name, "position", static_cast<unsigned>(at));
                }
                if (vpp != 3) {
                    continue;
                }
                const Vertex& a = vertices[size_t{t} * 3];
                const Vertex& b = vertices[size_t{t} * 3 + 1];
                const Vertex& c = vertices[size_t{t} * 3 + 2];
                const double area = 0.5 * ((double(b.position[0]) - a.position[0]) *
                                               (double(c.position[1]) - a.position[1]) -
                                           (double(c.position[0]) - a.position[0]) *
                                               (double(b.position[1]) - a.position[1]));
                signed_area[patch] += area;
                covered[patch] += std::fabs(area);
                negative += area < 0;
                positive += area > 0;
            }
            for (unsigned p = 0; p < patches && vpp == 3; ++p) {
                check(std::fabs(covered[p] - test.expected.area) < 1e-6, name, "covered area", p);
                check(std::fabs(std::fabs(signed_area[p]) - test.expected.area) < 1e-6, name,
                      "triangles overlap or turn over", p);
            }
            check(negative == 0 || positive == 0, name, "triangles turn both ways", negative);

            // Drawn with the back culled, the front shows where the picture has something: with
            // clockwise as the front, triangles that stream out clockwise (negative area) are
            // drawn.
            const unsigned char* pixels = bytes + kTargetBytes + 512;
            unsigned lit = 0;
            for (UINT i = 0; i < kTargetSize * kTargetSize; ++i) {
                lit += pixels[size_t{i} * 4] != 0;
            }
            check(!drawn || vpp != 3 || (lit > 0) == (front_ccw ? positive > 0 : negative > 0),
                  name, "the drawn picture and the winding disagree", lit);
            lit_in_either += lit;
            std::printf("tessstream: %s: %u triangles, winding %s, %s: %u pixels\n", name,
                        triangles, negative > 0 ? "clockwise" : "counterclockwise",
                        !drawn      ? "not drawn"
                        : front_ccw ? "front counterclockwise"
                                    : "front clockwise",
                        lit);
            readback->Unmap(0, nullptr);
            list->Release();
            pipeline->Release();
        }
        check(kind == 3 || lit_in_either > 0, test.expected.name, "nothing was drawn");
    }

    std::printf("tessstream: %u values wrong\n", wrong);
    ME_CloseHandle(fence_event);
    fence->Release();
    readback->Release();
    rtv_heap->Release();
    picture->Release();
    zero->Release();
    predicate->Release();
    counter->Release();
    target->Release();
    root->Release();
    allocator->Release();
    queue->Release();
    device->Release();
    return wrong == 0 ? 0 : 1;
}
