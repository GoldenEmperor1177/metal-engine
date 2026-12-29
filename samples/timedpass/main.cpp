// Timestamps between draws inside one render pass. A gradient is drawn first. Then come 1000 layers
// of a full-screen triangle, a timestamp, and 2000 more layers, and a last timestamp. The layers
// are blended so that they leave the picture alone but still cost the GPU time. The second stretch
// is twice the first. The picture, the gradient, has to survive the pass being split at each stamp.
// After the layers comes a tiny copy that depends on nothing, and one more timestamp: a GPU may run
// the copy beside the layers, and the time after it must still not be earlier than theirs.
#include <d3d12.h>
#include <dxgi1_4.h>
#include <metal_engine.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "triangle_shaders.h"

#define CHECK(expr)                                                                                \
    do {                                                                                           \
        const HRESULT hr_ = (expr);                                                                \
        if (FAILED(hr_)) {                                                                         \
            std::fprintf(stderr, "%s failed: 0x%08x\n", #expr, (unsigned)hr_);                     \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)

namespace {

struct Vertex {
    float position[3];
    float color[4];
};

void print_diagnostic(const char* message) {
    std::fprintf(stderr, "metal-engine: %s\n", message);
}

} // namespace

int main(int argc, char** argv) {
    const char* out_path = argc > 1 ? argv[1] : "timedpass.png";
    const UINT width = 1920;
    const UINT height = 1080;
    const UINT kFirst = 1000;  // layers before the first stretch ends
    const UINT kSecond = 3000; // layers in the whole pass
    const UINT frame_count = 2;

    ME_SetLogCallback(print_diagnostic);
    // With TIMEDPASS_DEBUG set, the program asks for the debug layer the way a Windows program
    // does, which turns on Metal's API validation. That has to happen before Metal is used, and
    // making a window uses it: with TIMEDPASS_DEBUG=late the request comes after the window and
    // the library says that it is too late.
    auto ask_for_debug_layer = [&]() -> HRESULT {
        ID3D12Debug* debug = nullptr;
        const HRESULT hr = D3D12GetDebugInterface(IID_PPV_ARGS(&debug));
        if (SUCCEEDED(hr)) {
            debug->EnableDebugLayer();
            debug->Release();
        }
        return hr;
    };
    const char* debug_mode = std::getenv("TIMEDPASS_DEBUG");
    const bool debug_late = debug_mode != nullptr && std::strcmp(debug_mode, "late") == 0;
    if (debug_mode != nullptr && !debug_late) {
        CHECK(ask_for_debug_layer());
    }
    HWND window = ME_CreateOffscreenWindow(width, height);
    if (debug_late) {
        CHECK(ask_for_debug_layer());
    }

    IDXGIFactory4* factory = nullptr;
    CHECK(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)));
    IDXGIAdapter1* adapter = nullptr;
    CHECK(factory->EnumAdapters1(0, &adapter));
    ID3D12Device* device = nullptr;
    CHECK(D3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)));

    D3D12_COMMAND_QUEUE_DESC queue_desc = {};
    queue_desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    ID3D12CommandQueue* queue = nullptr;
    CHECK(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)));
    // Names and markers show up in Xcode's Metal tools; they change nothing else.
    CHECK(queue->SetName(L"timedpass queue"));

    DXGI_SWAP_CHAIN_DESC1 chain_desc = {};
    chain_desc.Width = width;
    chain_desc.Height = height;
    chain_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    chain_desc.SampleDesc.Count = 1;
    chain_desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    chain_desc.BufferCount = frame_count;
    chain_desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    IDXGISwapChain1* chain1 = nullptr;
    CHECK(factory->CreateSwapChainForHwnd(queue, window, &chain_desc, nullptr, nullptr, &chain1));
    IDXGISwapChain3* chain = nullptr;
    CHECK(chain1->QueryInterface(IID_PPV_ARGS(&chain)));

    D3D12_DESCRIPTOR_HEAP_DESC heap_desc = {};
    heap_desc.NumDescriptors = frame_count;
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    ID3D12DescriptorHeap* rtv_heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&rtv_heap)));
    const UINT rtv_step = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

    ID3D12Resource* targets[frame_count] = {};
    D3D12_CPU_DESCRIPTOR_HANDLE handle = rtv_heap->GetCPUDescriptorHandleForHeapStart();
    for (UINT i = 0; i < frame_count; ++i) {
        CHECK(chain->GetBuffer(i, IID_PPV_ARGS(&targets[i])));
        device->CreateRenderTargetView(targets[i], nullptr, handle);
        handle.ptr += rtv_step;
    }

    ID3D12CommandAllocator* allocator = nullptr;
    CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)));

    D3D12_ROOT_SIGNATURE_DESC root_desc = {};
    root_desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
    ID3DBlob* signature = nullptr;
    ID3DBlob* errors = nullptr;
    CHECK(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &signature,
                                      &errors));
    ID3D12RootSignature* root_signature = nullptr;
    CHECK(device->CreateRootSignature(0, signature->GetBufferPointer(), signature->GetBufferSize(),
                                      IID_PPV_ARGS(&root_signature)));

    const D3D12_INPUT_ELEMENT_DESC layout[] = {{"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,
                                                D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
                                               {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 12,
                                                D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0}};
    D3D12_GRAPHICS_PIPELINE_STATE_DESC pso_desc = {};
    pso_desc.InputLayout = {layout, 2};
    pso_desc.pRootSignature = root_signature;
    pso_desc.VS = {kTriangleVS, kTriangleVSSize};
    pso_desc.PS = {kTrianglePS, kTrianglePSSize};
    pso_desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    pso_desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    auto& blend = pso_desc.BlendState.RenderTarget[0];
    blend.BlendEnable = TRUE;
    blend.SrcBlend = D3D12_BLEND_ZERO;
    blend.DestBlend = D3D12_BLEND_ONE;
    blend.BlendOp = D3D12_BLEND_OP_ADD;
    // Source times zero plus destination times one: the target keeps what it has.
    blend.SrcBlendAlpha = D3D12_BLEND_ZERO;
    blend.DestBlendAlpha = D3D12_BLEND_ONE;
    blend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
    blend.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    pso_desc.SampleMask = UINT_MAX;
    pso_desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pso_desc.NumRenderTargets = 1;
    pso_desc.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
    pso_desc.SampleDesc.Count = 1;
    ID3D12PipelineState* pipeline = nullptr;
    CHECK(device->CreateGraphicsPipelineState(&pso_desc, IID_PPV_ARGS(&pipeline)));
    blend.BlendEnable = FALSE;
    ID3D12PipelineState* opaque = nullptr;
    CHECK(device->CreateGraphicsPipelineState(&pso_desc, IID_PPV_ARGS(&opaque)));

    ID3D12GraphicsCommandList* list = nullptr;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, pipeline,
                                    IID_PPV_ARGS(&list)));
    CHECK(list->Close());

    // One triangle that covers the whole target.
    const Vertex vertices[] = {{{-1.0f, -1.0f, 0.0f}, {1.0f, 0.2f, 0.0f, 1.0f}},
                               {{3.0f, -1.0f, 0.0f}, {0.0f, 1.0f, 0.2f, 1.0f}},
                               {{-1.0f, 3.0f, 0.0f}, {0.2f, 0.0f, 1.0f, 1.0f}}};
    D3D12_HEAP_PROPERTIES upload_heap = {};
    upload_heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC buffer_desc = {};
    buffer_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer_desc.Width = sizeof(vertices);
    buffer_desc.Height = 1;
    buffer_desc.DepthOrArraySize = 1;
    buffer_desc.MipLevels = 1;
    buffer_desc.SampleDesc.Count = 1;
    buffer_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ID3D12Resource* vertex_buffer = nullptr;
    CHECK(device->CreateCommittedResource(&upload_heap, D3D12_HEAP_FLAG_NONE, &buffer_desc,
                                          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                          IID_PPV_ARGS(&vertex_buffer)));
    void* mapped = nullptr;
    CHECK(vertex_buffer->Map(0, nullptr, &mapped));
    std::memcpy(mapped, vertices, sizeof(vertices));
    vertex_buffer->Unmap(0, nullptr);
    CHECK(vertex_buffer->SetName(L"full-screen triangle"));

    D3D12_VERTEX_BUFFER_VIEW vertex_view = {};
    vertex_view.BufferLocation = vertex_buffer->GetGPUVirtualAddress();
    vertex_view.StrideInBytes = sizeof(Vertex);
    vertex_view.SizeInBytes = sizeof(vertices);

    D3D12_HEAP_PROPERTIES default_heap = {};
    default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    ID3D12Resource* copied = nullptr;
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &buffer_desc,
                                          D3D12_RESOURCE_STATE_COMMON, nullptr,
                                          IID_PPV_ARGS(&copied)));
    D3D12_QUERY_HEAP_DESC query_desc = {};
    query_desc.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
    query_desc.Count = 4;
    ID3D12QueryHeap* queries = nullptr;
    CHECK(device->CreateQueryHeap(&query_desc, IID_PPV_ARGS(&queries)));
    D3D12_HEAP_PROPERTIES readback_heap = {};
    readback_heap.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC readback_desc = buffer_desc;
    readback_desc.Width = 4 * sizeof(UINT64);
    ID3D12Resource* readback = nullptr;
    CHECK(device->CreateCommittedResource(&readback_heap, D3D12_HEAP_FLAG_NONE, &readback_desc,
                                          D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                          IID_PPV_ARGS(&readback)));
    UINT64 clock_gpu = 0;
    UINT64 clock_cpu = 0;
    const bool has_clock = SUCCEEDED(queue->GetClockCalibration(&clock_gpu, &clock_cpu));
    ID3D12Fence* fence = nullptr;
    CHECK(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
    HANDLE fence_event = ME_CreateEvent(FALSE, FALSE);
    UINT64 fence_value = 0;

    const D3D12_VIEWPORT viewport = {
        0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f};
    const D3D12_RECT scissor = {0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};

    // With TIMEDPASS_CAPTURE set to a path ending in .gputrace, and MTL_CAPTURE_ENABLED=1, the last
    // frame is recorded as a GPU trace.
    const char* capture_path = std::getenv("TIMEDPASS_CAPTURE");
    for (UINT frame = 0; frame < 3; ++frame) {
        const bool capture = capture_path != nullptr && frame == 2;
        if (capture) {
            CHECK(ME_BeginGpuCapture(capture_path));
        }
        const UINT index = chain->GetCurrentBackBufferIndex();
        CHECK(allocator->Reset());
        CHECK(list->Reset(allocator, opaque));

        list->SetGraphicsRootSignature(root_signature);
        list->RSSetViewports(1, &viewport);
        list->RSSetScissorRects(1, &scissor);

        D3D12_RESOURCE_BARRIER to_target = {};
        to_target.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        to_target.Transition.pResource = targets[index];
        to_target.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
        to_target.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
        to_target.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        list->ResourceBarrier(1, &to_target);

        D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtv_heap->GetCPUDescriptorHandleForHeapStart();
        rtv.ptr += static_cast<SIZE_T>(index) * rtv_step;
        list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
        const float clear_color[4] = {0.0f, 0.2f, 0.4f, 1.0f};
        list->ClearRenderTargetView(rtv, clear_color, 0, nullptr);
        list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        list->IASetVertexBuffers(0, 1, &vertex_view);
        list->BeginEvent(0, L"gradient", sizeof(L"gradient"));
        list->DrawInstanced(3, 1, 0, 0);
        list->EndEvent();
        list->SetPipelineState(pipeline);
        list->BeginEvent(0, L"layers", sizeof(L"layers"));
        list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 0);
        list->DrawInstanced(3, kFirst, 0, 0);
        list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 1);
        list->DrawInstanced(3, kSecond - kFirst, 0, 0);
        list->EndEvent();
        list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 2);
        list->CopyBufferRegion(copied, 0, vertex_buffer, 0, sizeof(vertices));
        list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 3);

        D3D12_RESOURCE_BARRIER to_present = to_target;
        to_present.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
        to_present.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
        list->ResourceBarrier(1, &to_present);
        list->ResolveQueryData(queries, D3D12_QUERY_TYPE_TIMESTAMP, 0, 4, readback, 0);
        CHECK(list->Close());

        ID3D12CommandList* lists[] = {list};
        queue->ExecuteCommandLists(1, lists);
        CHECK(chain->Present(1, 0));

        const UINT64 value = ++fence_value;
        CHECK(queue->Signal(fence, value));
        if (fence->GetCompletedValue() < value) {
            CHECK(fence->SetEventOnCompletion(value, fence_event));
            ME_WaitForSingleObject(fence_event, ME_INFINITE);
        }
        if (capture) {
            ME_EndGpuCapture();
        }
    }

    // The last frame ran with the pipeline already compiled. The second stretch holds twice the
    // layers of the first, so it should take about twice as long.
    UINT wrong = 0;
    // The debug layer's own checks: a correct program leaves the info queue empty, and
    // TIMEDPASS_DEBUG=misuse closes the closed list again, which it reports.
    if (debug_mode != nullptr && !debug_late) {
        ID3D12InfoQueue* info = nullptr;
        if (FAILED(device->QueryInterface(IID_PPV_ARGS(&info)))) {
            std::fprintf(stderr, "wrong: the info queue is missing\n");
            ++wrong;
        } else {
            const bool misuse = std::strcmp(debug_mode, "misuse") == 0;
            if (misuse) {
                list->Close();
            }
            const UINT64 stored = info->GetNumStoredMessages();
            std::printf("timedpass: the info queue holds %llu messages\n",
                        static_cast<unsigned long long>(stored));
            if (misuse != (stored != 0)) {
                std::fprintf(stderr, "wrong: %s\n",
                             misuse ? "the misuse was not reported" : "unexpected messages");
                ++wrong;
            }
            info->Release();
        }
    }
    if (has_clock) {
        UINT64 stamps[4] = {};
        const void* bytes = nullptr;
        CHECK(readback->Map(0, nullptr, const_cast<void**>(&bytes)));
        std::memcpy(stamps, bytes, sizeof(UINT64) * 4);
        readback->Unmap(0, nullptr);
        const double first = static_cast<double>(stamps[1] - stamps[0]) / 1e6;
        const double second = static_cast<double>(stamps[2] - stamps[1]) / 1e6;
        std::printf("timedpass: %u layers %.2f ms, then %u layers %.2f ms\n", kFirst, first,
                    kSecond - kFirst, second);
        auto expect = [&](bool ok, const char* what) {
            if (!ok) {
                std::fprintf(stderr, "wrong: %s\n", what);
                ++wrong;
            }
        };
        expect(stamps[0] != 0 && stamps[0] <= stamps[1] && stamps[1] <= stamps[2],
               "the times are written and in order");
        expect(stamps[2] <= stamps[3],
               "a time after a short copy is not earlier than the one before");
        expect(first > 0.2, "the first stretch takes measurable time");
        // A stamp inside the pass has to see the draws before it. Each stretch also carries a fixed
        // start-up cost, so twice the layers take clearly longer, not exactly twice as long.
        expect(second / first > 1.2 && second / first < 3.0,
               "twice the layers take clearly longer");
    } else {
        std::printf("timedpass: no timing checks, this GPU cannot read its clock\n");
    }

    CHECK(ME_SaveBackBufferPNG(chain, out_path));
    std::printf("wrote %s\n", out_path);

    ME_CloseHandle(fence_event);
    fence->Release();
    readback->Release();
    copied->Release();
    queries->Release();
    vertex_buffer->Release();
    list->Release();
    pipeline->Release();
    opaque->Release();
    root_signature->Release();
    signature->Release();
    allocator->Release();
    for (auto* target : targets) {
        target->Release();
    }
    rtv_heap->Release();
    chain->Release();
    chain1->Release();
    queue->Release();
    device->Release();
    adapter->Release();
    factory->Release();
    std::printf("timedpass: %u checks wrong\n", wrong);
    return wrong == 0 ? 0 : 1;
}
