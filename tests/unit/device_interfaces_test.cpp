#include <dxgi1_4.h>
#include <metal_engine.h>

#include <cstdlib>
#include <cstring>
#include <memory>
#include <random>
#include <vector>

#include "check.h"
#include "d3d12/api.h"
#include "fake_gpu.h"
#include "tests.h"
#include "triangle_shaders.h"

namespace {

// A subobject as programs write them: the type first, then the data, each at pointer alignment.
template <typename T, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE kType> struct alignas(void*) Sub {
    D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type = kType;
    T data{};
};

struct GraphicsStream {
    Sub<ID3D12RootSignature*, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE> root;
    Sub<D3D12_SHADER_BYTECODE, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VS> vs;
    Sub<D3D12_SHADER_BYTECODE, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS> ps;
    Sub<D3D12_INPUT_LAYOUT_DESC, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_INPUT_LAYOUT> layout;
    Sub<D3D12_RT_FORMAT_ARRAY, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS> targets;
    Sub<D3D12_RASTERIZER_DESC, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER> rasterizer;
};

} // namespace

void test_device_interfaces() {
    fake_gpus().assign({std::make_shared<FakeGpu>("fake", 1)});
    fake_log() = {};
    ID3D12Device* device = nullptr;
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)) == S_OK);

    // The same object answers for every version it implements, and not for the others.
    ID3D12Device1* d1 = nullptr;
    ID3D12Device2* d2 = nullptr;
    ID3D12Device3* d3 = nullptr;
    ID3D12Device4* d4 = nullptr;
    ID3D12Device5* d5 = nullptr;
    CHECK(device->QueryInterface(IID_PPV_ARGS(&d1)) == S_OK);
    CHECK(device->QueryInterface(IID_PPV_ARGS(&d2)) == S_OK);
    CHECK(device->QueryInterface(IID_PPV_ARGS(&d3)) == S_OK);
    CHECK(device->QueryInterface(IID_PPV_ARGS(&d4)) == S_OK);
    CHECK(device->QueryInterface(IID_PPV_ARGS(&d5)) == S_OK);
    // Up to Device10, whose newer methods refuse; Device11 is not implemented.
    ID3D12Device10* d10 = nullptr;
    CHECK(device->QueryInterface(IID_PPV_ARGS(&d10)) == S_OK);
    CHECK(static_cast<void*>(d10) == static_cast<void*>(device));
    D3D12_FEATURE_DATA_D3D12_OPTIONS12 options12{};
    CHECK(d10->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS12, &options12, sizeof options12) ==
              S_OK &&
          options12.EnhancedBarriersSupported);
    // Resources made with a description that has the sampler feedback fields, and with a layout in
    // place of a state, are made as the plain ones are.
    {
        D3D12_HEAP_PROPERTIES upload{};
        upload.Type = D3D12_HEAP_TYPE_UPLOAD;
        D3D12_HEAP_PROPERTIES standard{};
        standard.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC1 buffer{};
        buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        buffer.Width = 256;
        buffer.Height = 1;
        buffer.DepthOrArraySize = 1;
        buffer.MipLevels = 1;
        buffer.SampleDesc.Count = 1;
        buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        ID3D12Resource* made = nullptr;
        CHECK(d10->CreateCommittedResource3(&upload, D3D12_HEAP_FLAG_NONE, &buffer,
                                            D3D12_BARRIER_LAYOUT_UNDEFINED, nullptr, nullptr, 0,
                                            nullptr, IID_PPV_ARGS(&made)) == S_OK);
        CHECK(made->GetDesc().Width == 256 && made->Release() == 0);
        D3D12_RESOURCE_DESC1 texture = buffer;
        texture.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        texture.Width = 64;
        texture.Height = 64;
        texture.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        texture.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
        CHECK(d10->CreateCommittedResource3(&standard, D3D12_HEAP_FLAG_NONE, &texture,
                                            D3D12_BARRIER_LAYOUT_COMMON, nullptr, nullptr, 0,
                                            nullptr, IID_PPV_ARGS(&made)) == S_OK);
        CHECK(made->Release() == 0);
        CHECK(d10->CreateCommittedResource2(&standard, D3D12_HEAP_FLAG_NONE, &texture,
                                            D3D12_RESOURCE_STATE_COMMON, nullptr, nullptr,
                                            IID_PPV_ARGS(&made)) == S_OK);
        CHECK(made->Release() == 0);
        // Sampler feedback and protected sessions are not supported.
        texture.SamplerFeedbackMipRegion = {4, 4, 1};
        CHECK(d10->CreateCommittedResource3(&standard, D3D12_HEAP_FLAG_NONE, &texture,
                                            D3D12_BARRIER_LAYOUT_COMMON, nullptr, nullptr, 0,
                                            nullptr, IID_PPV_ARGS(&made)) == E_INVALIDARG);
        texture.SamplerFeedbackMipRegion = {};
        D3D12_RESOURCE_ALLOCATION_INFO1 placed[2]{};
        const D3D12_RESOURCE_DESC1 pair[2] = {texture, texture};
        const auto total = d10->GetResourceAllocationInfo2(0, 2, pair, placed);
        CHECK(total.SizeInBytes >= UINT64{2} * 64 * 64 * 4 &&
              placed[1].Offset >= placed[0].SizeInBytes);
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout{};
        UINT rows = 0;
        UINT64 row_size = 0;
        UINT64 bytes = 0;
        d10->GetCopyableFootprints1(&texture, 0, 1, 0, &layout, &rows, &row_size, &bytes);
        CHECK(rows == 64 && row_size == 256 && layout.Footprint.RowPitch == 256);
    }
    // A program that picks its Agility SDK reaches Direct3D 12 through D3D12GetInterface: the SDK
    // configuration, a device factory and the debug interface.
    {
        ID3D12SDKConfiguration1* sdk = nullptr;
        CHECK(D3D12GetInterface(CLSID_D3D12SDKConfiguration, IID_PPV_ARGS(&sdk)) == S_OK);
        CHECK(sdk->SetSDKVersion(614, ".\\D3D12\\") == S_OK);
        ID3D12DeviceFactory* factory = nullptr;
        CHECK(sdk->CreateDeviceFactory(614, ".\\D3D12\\", IID_PPV_ARGS(&factory)) == S_OK);
        CHECK(factory->SetFlags(D3D12_DEVICE_FACTORY_FLAG_ALLOW_RETURNING_EXISTING_DEVICE) == S_OK);
        CHECK(factory->GetFlags() == D3D12_DEVICE_FACTORY_FLAG_ALLOW_RETURNING_EXISTING_DEVICE);
        ID3D12Device* made = nullptr;
        CHECK(factory->CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&made)) == S_OK);
        CHECK(made->Release() == 0);
        ID3D12Debug* debug = nullptr;
        CHECK(factory->GetConfigurationInterface(CLSID_D3D12Debug, IID_PPV_ARGS(&debug)) == S_OK);
        CHECK(debug->Release() == 0);
        CHECK(factory->EnableExperimentalFeatures(0, nullptr, nullptr, nullptr) == S_OK);
        // What is not offered says so.
        ID3D12Debug* none = nullptr;
        CHECK(D3D12GetInterface(CLSID_D3D12Tools, IID_PPV_ARGS(&none)) == E_NOINTERFACE);
        CHECK(D3D12GetInterface(CLSID_D3D12SDKConfiguration, IID_PPV_ARGS(&none)) == E_NOINTERFACE);
        CHECK(factory->Release() == 0);
        CHECK(sdk->Release() == 0);
    }
    CHECK(d10->Release() == 6);
    CHECK(d5->Release() == 5);
    CHECK(static_cast<void*>(d1) == static_cast<void*>(device));
    CHECK(static_cast<void*>(d4) == static_cast<void*>(device));

    D3D12_ROOT_SIGNATURE_DESC root_desc{};
    root_desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
    ID3DBlob* blob = nullptr;
    CHECK(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, nullptr) ==
          S_OK);
    ID3D12RootSignature* root = nullptr;
    CHECK(d4->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                  IID_PPV_ARGS(&root)) == S_OK);
    blob->Release();

    // Device1: a wait on several fences, residency priorities.
    ID3D12Fence* fences[2] = {};
    CHECK(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fences[0])) == S_OK);
    CHECK(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fences[1])) == S_OK);
    // A shared handle of a fence opens as the same fence, by handle and by name, in this process.
    {
        HANDLE shared = nullptr;
        CHECK(device->CreateSharedHandle(fences[0], nullptr, GENERIC_ALL, L"unit-test-fence",
                                         &shared) == S_OK);
        ID3D12Fence* opened = nullptr;
        CHECK(device->OpenSharedHandle(shared, IID_PPV_ARGS(&opened)) == S_OK);
        CHECK(opened == fences[0]);
        opened->Release();
        HANDLE named = nullptr;
        CHECK(device->OpenSharedHandleByName(L"unit-test-fence", GENERIC_ALL, &named) == S_OK);
        CHECK(device->OpenSharedHandle(named, IID_PPV_ARGS(&opened)) == S_OK);
        CHECK(opened == fences[0]);
        opened->Release();
        HANDLE again = nullptr;
        CHECK(device->CreateSharedHandle(fences[1], nullptr, GENERIC_ALL, L"unit-test-fence",
                                         &again) != S_OK); // the name is taken
        HANDLE missing = nullptr;
        CHECK(device->OpenSharedHandleByName(L"no such name", GENERIC_ALL, &missing) != S_OK);
        CHECK(device->OpenSharedHandle(nullptr, IID_PPV_ARGS(&opened)) == E_INVALIDARG);
        ME_CloseHandle(named);
        ME_CloseHandle(shared);
    }
    const UINT64 values[2] = {3, 7};
    HANDLE all = ME_CreateEvent(FALSE, FALSE);
    HANDLE any = ME_CreateEvent(FALSE, FALSE);
    CHECK(d1->SetEventOnMultipleFenceCompletion(fences, values, 2,
                                                D3D12_MULTIPLE_FENCE_WAIT_FLAG_ALL, all) == S_OK);
    CHECK(d1->SetEventOnMultipleFenceCompletion(fences, values, 2,
                                                D3D12_MULTIPLE_FENCE_WAIT_FLAG_ANY, any) == S_OK);
    CHECK(ME_WaitForSingleObject(all, 0) == ME_WAIT_TIMEOUT);
    CHECK(ME_WaitForSingleObject(any, 0) == ME_WAIT_TIMEOUT);
    CHECK(fences[0]->Signal(3) == S_OK);
    CHECK(ME_WaitForSingleObject(any, 0) == ME_WAIT_OBJECT_0);
    CHECK(ME_WaitForSingleObject(all, 0) == ME_WAIT_TIMEOUT);
    CHECK(fences[1]->Signal(7) == S_OK);
    CHECK(ME_WaitForSingleObject(all, 0) == ME_WAIT_OBJECT_0);
    CHECK(d1->SetEventOnMultipleFenceCompletion(
              nullptr, values, 2, D3D12_MULTIPLE_FENCE_WAIT_FLAG_ALL, all) == E_INVALIDARG);
    CHECK(d1->SetEventOnMultipleFenceCompletion(
              fences, values, 0, D3D12_MULTIPLE_FENCE_WAIT_FLAG_ALL, all) == E_INVALIDARG);
    CHECK(d1->SetResidencyPriority(0, nullptr, nullptr) == S_OK);
    CHECK(d1->SetResidencyPriority(1, nullptr, nullptr) == E_INVALIDARG);

    // Device2: a pipeline from a stream gives the same pipeline as the plain description.
    const D3D12_INPUT_ELEMENT_DESC layout[2] = {{"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0,
                                                 D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
                                                {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 8,
                                                 D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0}};
    GraphicsStream stream;
    stream.root.data = root;
    stream.vs.data = {kTriangleVS, kTriangleVSSize};
    stream.ps.data = {kTrianglePS, kTrianglePSSize};
    stream.layout.data = {layout, 2};
    stream.targets.data.NumRenderTargets = 1;
    stream.targets.data.RTFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
    stream.rasterizer.data.FillMode = D3D12_FILL_MODE_SOLID;
    stream.rasterizer.data.CullMode = D3D12_CULL_MODE_NONE;
    D3D12_PIPELINE_STATE_STREAM_DESC desc{sizeof stream, &stream};
    const size_t before = fake_log().pipelines.size();
    ID3D12PipelineState* state = nullptr;
    CHECK(d2->CreatePipelineState(&desc, IID_PPV_ARGS(&state)) == S_OK && state != nullptr);
    CHECK(fake_log().pipelines.size() == before + 1);
    CHECK(fake_log().pipelines.back().color_formats.size() == 1);
    CHECK(fake_log().pipelines.back().cull_mode == D3D12_CULL_MODE_NONE);
    state->Release();
    state = nullptr;

    // Streams that cannot be right are refused.
    CHECK(d2->CreatePipelineState(nullptr, IID_PPV_ARGS(&state)) == E_INVALIDARG);
    D3D12_PIPELINE_STATE_STREAM_DESC cut{sizeof stream - 5, &stream};
    CHECK(d2->CreatePipelineState(&cut, IID_PPV_ARGS(&state)) == E_INVALIDARG);
    D3D12_PIPELINE_STATE_STREAM_DESC empty{0, &stream};
    CHECK(d2->CreatePipelineState(&empty, IID_PPV_ARGS(&state)) == E_INVALIDARG);
    GraphicsStream unknown = stream;
    const uint32_t nonsense = 999;
    std::memcpy(&unknown.ps.type, &nonsense, sizeof nonsense);
    D3D12_PIPELINE_STATE_STREAM_DESC unknown_desc{sizeof unknown, &unknown};
    CHECK(d2->CreatePipelineState(&unknown_desc, IID_PPV_ARGS(&state)) == E_INVALIDARG);
    struct Mixed {
        GraphicsStream graphics;
        Sub<D3D12_SHADER_BYTECODE, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CS> cs;
    } mixed{stream, {}};
    mixed.cs.data = {kTriangleVS, kTriangleVSSize};
    D3D12_PIPELINE_STATE_STREAM_DESC mixed_desc{sizeof mixed, &mixed};
    CHECK(d2->CreatePipelineState(&mixed_desc, IID_PPV_ARGS(&state)) == E_INVALIDARG);
    CHECK(state == nullptr);

    // Random damage to a good stream never gets past the checks as anything but an error or a
    // pipeline, whatever the bytes say.
    const char* seed_env = std::getenv("ME_STREAM_SEED");
    std::mt19937 random(
        seed_env != nullptr ? static_cast<uint32_t>(std::strtoul(seed_env, nullptr, 10)) : 7U);
    std::vector<unsigned char> bytes(sizeof stream);
    for (int round = 0; round < 3000; ++round) {
        std::memcpy(bytes.data(), &stream, sizeof stream);
        const int edits = 1 + static_cast<int>(random() % 6);
        for (int e = 0; e < edits; ++e) {
            bytes[random() % bytes.size()] = static_cast<unsigned char>(random());
        }
        // Pointers inside are the program's own; keep the shader and layout pointers valid.
        GraphicsStream damaged;
        std::memcpy(&damaged, bytes.data(), sizeof damaged);
        // A type that carries pointers, put over data that holds none, would make the pointers
        // out of whatever is there, which no runtime can check. Such damage is undone: to the
        // types of the parts with pointers, and of the others when they name such a type.
        damaged.root.type = stream.root.type;
        damaged.vs.type = stream.vs.type;
        damaged.ps.type = stream.ps.type;
        damaged.layout.type = stream.layout.type;
        // By reference: a copy of a damaged enumeration is a load of a value it does not have.
        const auto carries_pointers = [](const D3D12_PIPELINE_STATE_SUBOBJECT_TYPE& type) {
            int value = 0;
            std::memcpy(&value, &type, sizeof value);
            return (value >= 0 && value <= 7) || value == 12 || value == 19 || value == 22 ||
                   value == 24 || value == 25;
        };
        if (carries_pointers(damaged.targets.type)) {
            damaged.targets.type = stream.targets.type;
        }
        if (carries_pointers(damaged.rasterizer.type)) {
            damaged.rasterizer.type = stream.rasterizer.type;
        }
        damaged.root.data = root;
        damaged.vs.data.pShaderBytecode = kTriangleVS;
        damaged.ps.data.pShaderBytecode = kTrianglePS;
        damaged.vs.data.BytecodeLength = kTriangleVSSize;
        damaged.ps.data.BytecodeLength = kTrianglePSSize;
        damaged.layout.data.pInputElementDescs = layout;
        damaged.layout.data.NumElements = 2;
        ID3D12PipelineState* made = nullptr;
        D3D12_PIPELINE_STATE_STREAM_DESC damaged_desc{
            random() % 4 == 0 ? random() % sizeof damaged : sizeof damaged, &damaged};
        if (d2->CreatePipelineState(&damaged_desc, IID_PPV_ARGS(&made)) == S_OK &&
            made != nullptr) {
            made->Release();
        }
    }

    // Device3: residency queued with a fence, and heaps over memory the engine cannot adopt.
    ID3D12Fence* resident = nullptr;
    CHECK(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&resident)) == S_OK);
    CHECK(d3->EnqueueMakeResident(D3D12_RESIDENCY_FLAG_NONE, 0, nullptr, resident, 4) == S_OK);
    CHECK(resident->GetCompletedValue() == 4);
    CHECK(d3->EnqueueMakeResident(D3D12_RESIDENCY_FLAG_NONE, 0, nullptr, nullptr, 5) ==
          E_INVALIDARG);
    ID3D12Heap* heap = nullptr;
    CHECK(d3->OpenExistingHeapFromAddress(&before, IID_PPV_ARGS(&heap)) ==
          static_cast<HRESULT>(0x887A0004));

    // Device4: a list made closed, and the creation calls that take a protected session.
    ID3D12GraphicsCommandList* list = nullptr;
    CHECK(d4->CreateCommandList1(0, D3D12_COMMAND_LIST_TYPE_DIRECT, D3D12_COMMAND_LIST_FLAG_NONE,
                                 IID_PPV_ARGS(&list)) == S_OK);
    ID3D12CommandAllocator* allocator = nullptr;
    CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                         IID_PPV_ARGS(&allocator)) == S_OK);
    CHECK(list->Close() != S_OK); // it is closed already
    CHECK(list->Reset(allocator, nullptr) == S_OK);
    CHECK(list->Close() == S_OK);
    CHECK(d4->CreateCommandList1(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                 static_cast<D3D12_COMMAND_LIST_FLAGS>(9),
                                 IID_PPV_ARGS(&list)) == E_INVALIDARG);
    ID3D12ProtectedResourceSession* session = nullptr;
    D3D12_PROTECTED_RESOURCE_SESSION_DESC session_desc{};
    CHECK(d4->CreateProtectedResourceSession(&session_desc, IID_PPV_ARGS(&session)) ==
          static_cast<HRESULT>(0x887A0004));

    D3D12_RESOURCE_DESC buffers[2] = {};
    for (auto& b : buffers) {
        b.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        b.Width = 100;
        b.Height = 1;
        b.DepthOrArraySize = 1;
        b.MipLevels = 1;
        b.SampleDesc.Count = 1;
        b.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    }
    D3D12_RESOURCE_ALLOCATION_INFO1 where[2] = {};
    const D3D12_RESOURCE_ALLOCATION_INFO total =
        d4->GetResourceAllocationInfo1(0, 2, buffers, where);
    const D3D12_RESOURCE_ALLOCATION_INFO plain = device->GetResourceAllocationInfo(0, 2, buffers);
    CHECK(total.SizeInBytes == plain.SizeInBytes && total.Alignment == plain.Alignment);
    CHECK(where[0].Offset == 0 && where[1].Offset >= where[0].SizeInBytes);
    CHECK(where[1].Offset % where[1].Alignment == 0);

    ME_CloseHandle(all);
    ME_CloseHandle(any);
    list->Release();
    allocator->Release();
    resident->Release();
    fences[0]->Release();
    fences[1]->Release();
    root->Release();
    d4->Release();
    d3->Release();
    d2->Release();
    d1->Release();
    device->Release();
}

// The test plays a program with a bug, so the sanitizer is told not to object to the bad value.
__attribute__((no_sanitize("enum"))) static D3D12_HEAP_FLAGS flags_of(uint32_t bits) {
    D3D12_HEAP_FLAGS flags;
    std::memcpy(&flags, &bits, sizeof flags);
    return flags;
}

// Heap flags: which are refused, which are accepted, and what a committed resource may be.
void test_heap_flags() {
    fake_gpus().assign({std::make_shared<FakeGpu>("fake", 1)});
    ID3D12Device* device = nullptr;
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)) == S_OK);
    D3D12_HEAP_PROPERTIES properties{};
    properties.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC buffer{};
    buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer.Width = 64;
    buffer.Height = 1;
    buffer.DepthOrArraySize = 1;
    buffer.MipLevels = 1;
    buffer.SampleDesc.Count = 1;
    buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    D3D12_RESOURCE_DESC texture{};
    texture.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    texture.Width = 8;
    texture.Height = 8;
    texture.DepthOrArraySize = 1;
    texture.MipLevels = 1;
    texture.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    texture.SampleDesc.Count = 1;
    auto make = [&](const D3D12_RESOURCE_DESC& desc, uint32_t flags) {
        ID3D12Resource* resource = nullptr;
        const HRESULT hr = device->CreateCommittedResource(&properties, flags_of(flags), &desc,
                                                           D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                           IID_PPV_ARGS(&resource));
        if (resource != nullptr) {
            resource->Release();
        }
        return hr;
    };
    CHECK(make(buffer, 0) == S_OK);
    CHECK(make(buffer, 0x800) == S_OK);               // created not resident
    CHECK(make(buffer, 0x1000) == S_OK);              // not zeroed
    CHECK(make(buffer, 0x400) == S_OK);               // shader atomics
    CHECK(make(buffer, 0x4) == E_INVALIDARG);         // denies buffers
    CHECK(make(texture, 0x4) == S_OK);                // a texture is not a buffer
    CHECK(make(texture, 0x80) == E_INVALIDARG);       // denies textures that are not targets
    CHECK(make(buffer, 0xC4) == E_INVALIDARG);        // denies everything
    CHECK(make(buffer, 0x2000) == E_INVALIDARG);      // not a flag
    CHECK(make(buffer, 0x80000000u) == E_INVALIDARG); // not a flag
    CHECK(make(buffer, 0x1) == static_cast<HRESULT>(0x887A0004)); // shared
    D3D12_RESOURCE_DESC target = texture;
    target.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    CHECK(make(target, 0x40) == E_INVALIDARG); // denies targets
    CHECK(make(target, 0x80) == S_OK);

    D3D12_HEAP_DESC heap_desc{};
    heap_desc.SizeInBytes = 65536;
    heap_desc.Properties.Type = D3D12_HEAP_TYPE_DEFAULT;
    ID3D12Heap* heap = nullptr;
    CHECK(device->CreateHeap(&heap_desc, IID_PPV_ARGS(&heap)) == S_OK);
    heap->Release();
    heap_desc.Flags = flags_of(0x4000);
    CHECK(device->CreateHeap(&heap_desc, IID_PPV_ARGS(&heap)) == E_INVALIDARG);
    heap_desc.Flags = flags_of(0xC4);
    CHECK(device->CreateHeap(&heap_desc, IID_PPV_ARGS(&heap)) == E_INVALIDARG);
    heap_desc.Flags = flags_of(0x20);
    CHECK(device->CreateHeap(&heap_desc, IID_PPV_ARGS(&heap)) == static_cast<HRESULT>(0x887A0004));
    heap_desc.Flags = flags_of(0x800);
    CHECK(device->CreateHeap(&heap_desc, IID_PPV_ARGS(&heap)) == S_OK);
    heap->Release();
    device->Release();
}
