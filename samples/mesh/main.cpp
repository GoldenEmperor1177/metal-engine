// Draws with a mesh shader, to compare with Direct3D 12.
#include <d3d12.h>
#include <dxgi1_4.h>
#include <metal_engine.h>

#include <cstdint>
#include <cstdio>
#include <cstring>

#include "mesh_shaders.h"

#define CHECK(expr)                                                                                \
    do {                                                                                           \
        const HRESULT hr_ = (expr);                                                                \
        if (FAILED(hr_)) {                                                                         \
            std::fprintf(stderr, "%s failed: 0x%08x\n", #expr, (unsigned)hr_);                     \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)

namespace {

// A subobject of a pipeline state stream: its type, then its data, at pointer alignment.
template <typename T, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE kType> struct alignas(void*) Sub {
    D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type = kType;
    T data{};
};

struct MeshStream {
    Sub<ID3D12RootSignature*, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE> root;
    Sub<D3D12_SHADER_BYTECODE, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_MS> ms;
    Sub<D3D12_SHADER_BYTECODE, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS> ps;
    Sub<D3D12_RT_FORMAT_ARRAY, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS> targets;
    Sub<D3D12_RASTERIZER_DESC, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER> rasterizer;
    Sub<D3D12_SHADER_BYTECODE, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_AS> as;
};

bool has_mesh_shaders(ID3D12Device* device) {
    D3D12_FEATURE_DATA_D3D12_OPTIONS7 options = {};
    return SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS7, &options,
                                                 sizeof(options))) &&
           options.MeshShaderTier != D3D12_MESH_SHADER_TIER_NOT_SUPPORTED;
}

#ifdef ME_NATIVE_D3D12
// On Windows a GPU without mesh shaders gives way to the software rasterizer, which has them, so
// that there is something to compare the Mac's picture with.
void use_warp_without_mesh_shaders(ID3D12Device*& device) {
    if (has_mesh_shaders(device)) {
        return;
    }
    IDXGIFactory4* factory = nullptr;
    IDXGIAdapter* warp = nullptr;
    ID3D12Device* software = nullptr;
    if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) &&
        SUCCEEDED(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp))) &&
        SUCCEEDED(D3D12CreateDevice(warp, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&software)))) {
        std::printf("mesh: the GPU has no mesh shaders, using the software rasterizer\n");
        device->Release();
        device = software;
    }
    if (warp != nullptr) {
        warp->Release();
    }
    if (factory != nullptr) {
        factory->Release();
    }
}
#endif

void print_diagnostic(const char* message) {
    std::fprintf(stderr, "metal-engine: %s\n", message);
}

} // namespace

int main(int argc, char** argv) {
    const char* out_path = argc > 1 ? argv[1] : "mesh.png";
    const UINT width = 640;
    const UINT height = 360;
    const UINT frame_count = 2;

    ME_SetLogCallback(print_diagnostic);
    HWND window = ME_CreateOffscreenWindow(width, height);

    IDXGIFactory4* factory = nullptr;
    CHECK(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)));
    IDXGIAdapter1* adapter = nullptr;
    CHECK(factory->EnumAdapters1(0, &adapter));
    ID3D12Device* device = nullptr;
    CHECK(D3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)));

#ifdef ME_NATIVE_D3D12
    use_warp_without_mesh_shaders(device);
#endif
    if (!has_mesh_shaders(device)) {
        std::printf("this device has no mesh shaders, nothing to check\n");
        return 0;
    }

    D3D12_COMMAND_QUEUE_DESC queue_desc = {};
    queue_desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    ID3D12CommandQueue* queue = nullptr;
    CHECK(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)));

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

    D3D12_ROOT_PARAMETER parameters[3] = {};
    parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameters[0].Constants.Num32BitValues = 1;
    parameters[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_MESH;
    parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    parameters[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_MESH;
    parameters[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameters[2].Constants.ShaderRegister = 1;
    parameters[2].Constants.Num32BitValues = 1;
    parameters[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_AMPLIFICATION;
    D3D12_ROOT_SIGNATURE_DESC root_desc = {};
    root_desc.NumParameters = 3;
    root_desc.pParameters = parameters;
    ID3DBlob* signature = nullptr;
    ID3DBlob* errors = nullptr;
    CHECK(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &signature,
                                      &errors));
    ID3D12RootSignature* root_signature = nullptr;
    CHECK(device->CreateRootSignature(0, signature->GetBufferPointer(), signature->GetBufferSize(),
                                      IID_PPV_ARGS(&root_signature)));

    ID3D12Device2* device2 = nullptr;
    CHECK(device->QueryInterface(IID_PPV_ARGS(&device2)));
    MeshStream stream;
    stream.root.data = root_signature;
    stream.ms.data = {kMeshMS, kMeshMSSize};
    stream.ps.data = {kMeshPS, kMeshPSSize};
    stream.targets.data.NumRenderTargets = 1;
    stream.targets.data.RTFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
    stream.rasterizer.data.FillMode = D3D12_FILL_MODE_SOLID;
    stream.rasterizer.data.CullMode = D3D12_CULL_MODE_NONE;
    const D3D12_PIPELINE_STATE_STREAM_DESC stream_desc = {sizeof(stream), &stream};
    ID3D12PipelineState* pipeline = nullptr;
    CHECK(device2->CreatePipelineState(&stream_desc, IID_PPV_ARGS(&pipeline)));
    stream.ms.data = {kMeshBelow, kMeshBelowSize};
    stream.as.data = {kMeshAS, kMeshASSize};
    ID3D12PipelineState* amplified = nullptr;
    CHECK(device2->CreatePipelineState(&stream_desc, IID_PPV_ARGS(&amplified)));

    ID3D12GraphicsCommandList* list = nullptr;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, pipeline,
                                    IID_PPV_ARGS(&list)));
    CHECK(list->Close());

    float colors[8][4] = {};
    for (UINT i = 0; i < 8; ++i) {
        colors[i][0] = static_cast<float>(i & 1);
        colors[i][1] = static_cast<float>((i >> 1) & 1);
        colors[i][2] = static_cast<float>((i >> 2) & 1) * 0.75f + 0.25f;
        colors[i][3] = 1.0f;
    }
    D3D12_HEAP_PROPERTIES upload_heap = {};
    upload_heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC color_desc = {};
    color_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    color_desc.Width = sizeof(colors);
    color_desc.Height = 1;
    color_desc.DepthOrArraySize = 1;
    color_desc.MipLevels = 1;
    color_desc.SampleDesc.Count = 1;
    color_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ID3D12Resource* color_buffer = nullptr;
    CHECK(device->CreateCommittedResource(&upload_heap, D3D12_HEAP_FLAG_NONE, &color_desc,
                                          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                          IID_PPV_ARGS(&color_buffer)));
    void* mapped = nullptr;
    CHECK(color_buffer->Map(0, nullptr, &mapped));
    std::memcpy(mapped, colors, sizeof(colors));
    color_buffer->Unmap(0, nullptr);

    // The amplified draw runs by ExecuteIndirect, from arguments in a buffer, with the same result.
    D3D12_INDIRECT_ARGUMENT_DESC indirect_argument = {};
    indirect_argument.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH_MESH;
    D3D12_COMMAND_SIGNATURE_DESC signature_desc = {};
    signature_desc.ByteStride = sizeof(D3D12_DISPATCH_MESH_ARGUMENTS);
    signature_desc.NumArgumentDescs = 1;
    signature_desc.pArgumentDescs = &indirect_argument;
    ID3D12CommandSignature* mesh_signature = nullptr;
    CHECK(device->CreateCommandSignature(&signature_desc, nullptr, IID_PPV_ARGS(&mesh_signature)));
    D3D12_RESOURCE_DESC arguments_desc = color_desc;
    arguments_desc.Width = sizeof(D3D12_DISPATCH_MESH_ARGUMENTS);
    ID3D12Resource* arguments = nullptr;
    CHECK(device->CreateCommittedResource(&upload_heap, D3D12_HEAP_FLAG_NONE, &arguments_desc,
                                          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                          IID_PPV_ARGS(&arguments)));
    CHECK(arguments->Map(0, nullptr, &mapped));
    const D3D12_DISPATCH_MESH_ARGUMENTS one_group = {1, 1, 1};
    std::memcpy(mapped, &one_group, sizeof(one_group));
    arguments->Unmap(0, nullptr);

    ID3D12Fence* fence = nullptr;
    CHECK(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
    HANDLE fence_event = ME_CreateEvent(FALSE, FALSE);
    UINT64 fence_value = 0;

    const D3D12_VIEWPORT viewport = {
        0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f};
    const D3D12_RECT scissor = {0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};

    ID3D12GraphicsCommandList6* mesh_list = nullptr;
    CHECK(list->QueryInterface(IID_PPV_ARGS(&mesh_list)));

    for (UINT frame = 0; frame < 3; ++frame) {
        const UINT index = chain->GetCurrentBackBufferIndex();
        CHECK(allocator->Reset());
        CHECK(list->Reset(allocator, pipeline));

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
        const float scale = 0.9f;
        list->SetGraphicsRoot32BitConstants(0, 1, &scale, 0);
        list->SetGraphicsRootShaderResourceView(1, color_buffer->GetGPUVirtualAddress());
        mesh_list->DispatchMesh(4, 2, 1);
        const UINT first_row = 2;
        list->SetPipelineState(amplified);
        list->SetGraphicsRoot32BitConstants(2, 1, &first_row, 0);
        list->ExecuteIndirect(mesh_signature, 1, arguments, 0, nullptr, 0);

        D3D12_RESOURCE_BARRIER to_present = to_target;
        to_present.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
        to_present.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
        list->ResourceBarrier(1, &to_present);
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
    }

    CHECK(ME_SaveBackBufferPNG(chain, out_path));
    std::printf("wrote %s\n", out_path);

    ME_CloseHandle(fence_event);
    fence->Release();
    color_buffer->Release();
    arguments->Release();
    mesh_signature->Release();
    amplified->Release();
    mesh_list->Release();
    device2->Release();
    list->Release();
    pipeline->Release();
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
    return 0;
}
