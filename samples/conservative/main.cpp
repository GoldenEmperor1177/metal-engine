// Conservative rasterization: triangles drawn with it must cover every pixel they touch. Each
// triangle is drawn twice, normally and conservatively, and the lit pixels are compared with a
// test of which pixel squares the triangle touches.
#include <d3d12.h>
#include <metal_engine.h>

#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "conservative_shaders.h"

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

constexpr UINT kSize = 8;
constexpr UINT kPitch = 256;

struct Point {
    double x, y;
};

// Whether the triangle touches the square [x, x + 1] by [y, y + 1], made larger on every side by
// margin: no separating axis among the axes of the square and the normals of the triangle's edges.
bool touches(const Point t[3], int x, int y, double margin = 0.0) {
    const Point square[4] = {{double(x) - margin, double(y) - margin},
                             {double(x + 1) + margin, double(y) - margin},
                             {double(x + 1) + margin, double(y + 1) + margin},
                             {double(x) - margin, double(y + 1) + margin}};
    const auto separated = [&](double ax, double ay) {
        double tri_min = 1e30, tri_max = -1e30, sq_min = 1e30, sq_max = -1e30;
        for (int i = 0; i < 3; ++i) {
            const double v = t[i].x * ax + t[i].y * ay;
            tri_min = std::fmin(tri_min, v);
            tri_max = std::fmax(tri_max, v);
        }
        for (const Point& p : square) {
            const double v = p.x * ax + p.y * ay;
            sq_min = std::fmin(sq_min, v);
            sq_max = std::fmax(sq_max, v);
        }
        return tri_max < sq_min || sq_max < tri_min;
    };
    if (separated(1, 0) || separated(0, 1)) {
        return false;
    }
    for (int i = 0; i < 3; ++i) {
        const Point& a = t[i];
        const Point& b = t[(i + 1) % 3];
        if (separated(b.y - a.y, a.x - b.x)) {
            return false;
        }
    }
    return true;
}

} // namespace

int main() {
    ME_SetLogCallback(print_diagnostic);
    ID3D12Device* device = nullptr;
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)));
    D3D12_FEATURE_DATA_D3D12_OPTIONS options = {};
    CHECK(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &options, sizeof(options)));
    // The rasterizer places corners on a grid of 1/256 pixel, so no tier is better than that.
    const double margin =
        options.ConservativeRasterizationTier == D3D12_CONSERVATIVE_RASTERIZATION_TIER_1
            ? 0.5
            : 1.0 / 128;
    if (options.ConservativeRasterizationTier ==
        D3D12_CONSERVATIVE_RASTERIZATION_TIER_NOT_SUPPORTED) {
        std::printf("this device has no conservative rasterization\n");
        return 0;
    }
    D3D12_COMMAND_QUEUE_DESC queue_desc = {};
    ID3D12CommandQueue* queue = nullptr;
    CHECK(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)));
    ID3D12CommandAllocator* allocator = nullptr;
    CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)));

    D3D12_ROOT_PARAMETER parameter = {};
    parameter.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameter.Constants.Num32BitValues = 8;
    parameter.ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
    D3D12_ROOT_SIGNATURE_DESC root_desc = {};
    root_desc.NumParameters = 1;
    root_desc.pParameters = &parameter;
    ID3DBlob* blob = nullptr;
    CHECK(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, nullptr));
    ID3D12RootSignature* root = nullptr;
    CHECK(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                      IID_PPV_ARGS(&root)));
    blob->Release();

    ID3D12PipelineState* pipelines[2] = {};
    for (int mode = 0; mode < 2; ++mode) {
        D3D12_GRAPHICS_PIPELINE_STATE_DESC pso = {};
        pso.pRootSignature = root;
        pso.VS = {kConservativeVS, kConservativeVSSize};
        pso.PS = {kConservativePS, kConservativePSSize};
        pso.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        pso.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        pso.RasterizerState.DepthClipEnable = TRUE;
        pso.RasterizerState.ConservativeRaster = mode == 0
                                                     ? D3D12_CONSERVATIVE_RASTERIZATION_MODE_OFF
                                                     : D3D12_CONSERVATIVE_RASTERIZATION_MODE_ON;
        pso.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        pso.SampleMask = UINT_MAX;
        pso.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        pso.NumRenderTargets = 1;
        pso.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
        pso.SampleDesc.Count = 1;
        CHECK(device->CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&pipelines[mode])));
    }

    D3D12_HEAP_PROPERTIES default_heap = {};
    default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_HEAP_PROPERTIES readback_heap = {};
    readback_heap.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC picture_desc = {};
    picture_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    picture_desc.Width = kSize;
    picture_desc.Height = kSize;
    picture_desc.DepthOrArraySize = 1;
    picture_desc.MipLevels = 1;
    picture_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    picture_desc.SampleDesc.Count = 1;
    picture_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    ID3D12Resource* picture = nullptr;
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &picture_desc,
                                          D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr,
                                          IID_PPV_ARGS(&picture)));
    D3D12_DESCRIPTOR_HEAP_DESC heap_desc = {};
    heap_desc.NumDescriptors = 1;
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    ID3D12DescriptorHeap* rtv_heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&rtv_heap)));
    const D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtv_heap->GetCPUDescriptorHandleForHeapStart();
    device->CreateRenderTargetView(picture, nullptr, rtv);
    D3D12_RESOURCE_DESC readback_desc = {};
    readback_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    readback_desc.Width = UINT64{kPitch} * kSize;
    readback_desc.Height = 1;
    readback_desc.DepthOrArraySize = 1;
    readback_desc.MipLevels = 1;
    readback_desc.SampleDesc.Count = 1;
    readback_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ID3D12Resource* readback = nullptr;
    CHECK(device->CreateCommittedResource(&readback_heap, D3D12_HEAP_FLAG_NONE, &readback_desc,
                                          D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                          IID_PPV_ARGS(&readback)));
    ID3D12Fence* fence = nullptr;
    CHECK(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
    HANDLE fence_event = ME_CreateEvent(FALSE, FALSE);
    UINT64 fence_value = 0;

    // Triangles that miss pixel centers by a little or a lot, thin and wide, and one that is very
    // small inside a pixel.
    const Point triangles[4][3] = {
        {{3.10, 3.10}, {3.45, 3.15}, {3.15, 3.40}},
        {{1.30, 1.20}, {6.60, 2.10}, {3.10, 6.40}},
        {{0.55, 5.55}, {7.40, 5.80}, {0.60, 6.05}},
        {{2.25, 0.30}, {5.65, 4.35}, {1.15, 3.75}},
    };
    unsigned wrong = 0;
    for (int which = 0; which < 4; ++which) {
        float corners[8] = {};
        for (size_t i = 0; i < 3; ++i) {
            corners[i * 2] = static_cast<float>(triangles[which][i].x);
            corners[i * 2 + 1] = static_cast<float>(triangles[which][i].y);
        }
        bool lit[2][kSize][kSize] = {};
        for (int mode = 0; mode < 2; ++mode) {
            ID3D12GraphicsCommandList* list = nullptr;
            CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator,
                                            pipelines[mode], IID_PPV_ARGS(&list)));
            const float black[4] = {0, 0, 0, 1};
            list->ClearRenderTargetView(rtv, black, 0, nullptr);
            list->SetGraphicsRootSignature(root);
            list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
            const D3D12_VIEWPORT viewport = {0, 0, float(kSize), float(kSize), 0, 1};
            const D3D12_RECT scissor = {0, 0, LONG(kSize), LONG(kSize)};
            list->RSSetViewports(1, &viewport);
            list->RSSetScissorRects(1, &scissor);
            list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            list->SetGraphicsRoot32BitConstants(0, 8, corners, 0);
            list->DrawInstanced(3, 1, 0, 0);
            D3D12_RESOURCE_BARRIER barrier = {};
            barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            barrier.Transition.pResource = picture;
            barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
            barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
            list->ResourceBarrier(1, &barrier);
            D3D12_TEXTURE_COPY_LOCATION to = {};
            to.pResource = readback;
            to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            to.PlacedFootprint.Footprint = {DXGI_FORMAT_R8G8B8A8_UNORM, kSize, kSize, 1, kPitch};
            D3D12_TEXTURE_COPY_LOCATION from = {};
            from.pResource = picture;
            from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
            barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
            barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
            list->ResourceBarrier(1, &barrier);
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
            for (UINT y = 0; y < kSize; ++y) {
                for (UINT x = 0; x < kSize; ++x) {
                    lit[mode][y][x] = bytes[size_t{y} * kPitch + size_t{x} * 4] > 128;
                }
            }
            readback->Unmap(0, nullptr);
            list->Release();
        }
        unsigned plain = 0, widened = 0;
        for (int y = 0; y < int(kSize); ++y) {
            for (int x = 0; x < int(kSize); ++x) {
                plain += lit[0][y][x] ? 1U : 0U;
                widened += lit[1][y][x] ? 1U : 0U;
                const bool want = touches(triangles[which], x, y);
                // Pixels the triangle touches are within the tolerance of the tier, which is how
                // far from the triangle a pixel may still be lit (1/2 pixel for tier 1, and
                // the grid the rasterizer places corners on for the others).
                const bool allowed = touches(triangles[which], x, y, margin);
                // What the plain draw lights, the conservative one lights too, and it lights
                // every pixel the triangle touches and none farther than the tolerance.
                if (lit[0][y][x] && !lit[1][y][x]) {
                    std::printf("conservative: triangle %d lost pixel (%d, %d)\n", which, x, y);
                    ++wrong;
                } else if (want ? !lit[1][y][x] : (lit[1][y][x] && !allowed)) {
                    std::printf("conservative: triangle %d pixel (%d, %d) is %s, expected %s\n",
                                which, x, y, lit[1][y][x] ? "lit" : "dark", want ? "lit" : "dark");
                    ++wrong;
                }
            }
        }
        std::printf("conservative: triangle %d lights %u pixels, %u conservatively\n", which, plain,
                    widened);
    }
    std::printf("conservative: %u pixels wrong\n", wrong);

    ME_CloseHandle(fence_event);
    fence->Release();
    readback->Release();
    rtv_heap->Release();
    picture->Release();
    pipelines[0]->Release();
    pipelines[1]->Release();
    root->Release();
    allocator->Release();
    queue->Release();
    device->Release();
    return wrong == 0 ? 0 : 1;
}
