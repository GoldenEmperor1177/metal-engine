#include <dxgi1_4.h>

#include <cstring>
#include <memory>
#include <vector>

#include "check.h"
#include "d3d12/api.h"
#include "fake_gpu.h"
#include "tests.h"
#include "triangle_shaders.h"

// A pipeline library keeps pipelines by name; loading one needs the description it was stored
// with, also after the library has gone to bytes and back.
void test_pipeline_library() {
    fake_gpus().assign({std::make_shared<FakeGpu>("fake", 1)});
    fake_log() = {};
    ID3D12Device1* device = nullptr;
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)) == S_OK);
    D3D12_ROOT_SIGNATURE_DESC root_desc{};
    root_desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
    ID3DBlob* blob = nullptr;
    CHECK(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, nullptr) ==
          S_OK);
    ID3D12RootSignature* root = nullptr;
    CHECK(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                      IID_PPV_ARGS(&root)) == S_OK);
    blob->Release();
    const D3D12_INPUT_ELEMENT_DESC layout[2] = {{"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0,
                                                 D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
                                                {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 8,
                                                 D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0}};
    D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
    desc.pRootSignature = root;
    desc.VS = {kTriangleVS, kTriangleVSSize};
    desc.PS = {kTrianglePS, kTrianglePSSize};
    desc.InputLayout = {layout, 2};
    desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    desc.NumRenderTargets = 1;
    desc.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.SampleMask = 0xffffffff;
    desc.BlendState.RenderTarget[0].RenderTargetWriteMask = 0xf;
    desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    ID3D12PipelineState* pipeline = nullptr;
    CHECK(device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&pipeline)) == S_OK);

    ID3D12PipelineLibrary* library = nullptr;
    CHECK(device->CreatePipelineLibrary(nullptr, 0, IID_PPV_ARGS(&library)) == S_OK);
    ID3D12PipelineState* loaded = nullptr;
    CHECK(library->LoadGraphicsPipeline(L"a", &desc, IID_PPV_ARGS(&loaded)) == E_INVALIDARG);
    CHECK(library->StorePipeline(L"a", pipeline) == S_OK);
    CHECK(library->StorePipeline(L"a", pipeline) == E_INVALIDARG);
    std::vector<unsigned char> bytes(library->GetSerializedSize());
    CHECK(library->Serialize(bytes.data(), bytes.size() - 1) == E_INVALIDARG);
    CHECK(library->Serialize(bytes.data(), bytes.size()) == S_OK);
    library->Release();

    CHECK(device->CreatePipelineLibrary(bytes.data(), bytes.size(), IID_PPV_ARGS(&library)) ==
          S_OK);
    CHECK(library->LoadGraphicsPipeline(L"a", &desc, IID_PPV_ARGS(&loaded)) == S_OK);
    loaded->Release();
    desc.RTVFormats[0] = DXGI_FORMAT_B8G8R8A8_UNORM;
    CHECK(library->LoadGraphicsPipeline(L"a", &desc, IID_PPV_ARGS(&loaded)) == E_INVALIDARG);
    desc.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
    library->Release();

    // Bytes cut short at any point, or not from a library, are refused.
    for (size_t length = 1; length < bytes.size(); ++length) {
        CHECK(FAILED(device->CreatePipelineLibrary(bytes.data(), length, IID_PPV_ARGS(&library))));
    }

    // The cached blob of a pipeline is accepted for the same description and no other.
    ID3DBlob* cached = nullptr;
    CHECK(pipeline->GetCachedBlob(&cached) == S_OK);
    desc.CachedPSO = {cached->GetBufferPointer(), cached->GetBufferSize()};
    CHECK(device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&loaded)) == S_OK);
    loaded->Release();
    desc.RTVFormats[0] = DXGI_FORMAT_B8G8R8A8_UNORM;
    CHECK(device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&loaded)) == E_INVALIDARG);
    cached->Release();

    ID3D12Fence* fence = nullptr;
    CHECK(device->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&fence)) == S_OK);
    ID3D12Fence1* newer = nullptr;
    CHECK(fence->QueryInterface(IID_PPV_ARGS(&newer)) == S_OK);
    CHECK(newer->GetCreationFlags() == D3D12_FENCE_FLAG_SHARED);
    newer->Release();
    fence->Release();

    pipeline->Release();
    root->Release();
    CHECK(device->Release() == 0);
}
