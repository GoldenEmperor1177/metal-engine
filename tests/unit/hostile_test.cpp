// Every descriptor the layer accepts, with one enumeration field overwritten by garbage. The call
// has to fail cleanly: no crash and, under the sanitizers, no undefined behavior.
#include <dxgi1_4.h>

#include <cstring>
#include <memory>

#include "check.h"
#include "d3d12/api.h"
#include "fake_gpu.h"
#include "tests.h"
#include "triangle_shaders.h"

namespace {

template <typename T> void poison(T& field) {
    std::memset(&field, 0xAB, sizeof(field));
}

} // namespace

void test_hostile() {
    fake_gpus().assign({std::make_shared<FakeGpu>("fake", 1)});
    ID3D12Device* device = nullptr;
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)) == S_OK);

    D3D12_COMMAND_QUEUE_DESC queue_desc{};
    poison(queue_desc.Type);
    ID3D12CommandQueue* queue = nullptr;
    CHECK(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)) == E_INVALIDARG);

    D3D12_DESCRIPTOR_HEAP_DESC heap_desc{};
    heap_desc.NumDescriptors = 1;
    poison(heap_desc.Type);
    ID3D12DescriptorHeap* heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&heap)) == E_INVALIDARG);

    D3D12_HEAP_PROPERTIES upload{};
    upload.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC resource_desc{};
    resource_desc.Width = 16;
    resource_desc.Height = 1;
    resource_desc.DepthOrArraySize = 1;
    resource_desc.MipLevels = 1;
    resource_desc.SampleDesc.Count = 1;
    poison(resource_desc.Dimension);
    ID3D12Resource* resource = nullptr;
    CHECK(FAILED(device->CreateCommittedResource(&upload, D3D12_HEAP_FLAG_NONE, &resource_desc,
                                                 D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                 IID_PPV_ARGS(&resource))));
    resource_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    poison(upload.Type);
    CHECK(FAILED(device->CreateCommittedResource(&upload, D3D12_HEAP_FLAG_NONE, &resource_desc,
                                                 D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                 IID_PPV_ARGS(&resource))));

    D3D12_ROOT_PARAMETER param{};
    param.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    param.Constants = {0, 0, 1};
    D3D12_ROOT_SIGNATURE_DESC root_desc{};
    root_desc.NumParameters = 1;
    root_desc.pParameters = &param;
    ID3DBlob* blob = nullptr;
    poison(param.ParameterType);
    CHECK(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, nullptr) ==
          E_INVALIDARG);
    param.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    poison(param.ShaderVisibility);
    CHECK(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, nullptr) ==
          E_INVALIDARG);
    CHECK(blob == nullptr);

    D3D12_ROOT_SIGNATURE_DESC empty_root{};
    CHECK(D3D12SerializeRootSignature(&empty_root, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob,
                                      nullptr) == S_OK);
    ID3D12RootSignature* root = nullptr;
    CHECK(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                      IID_PPV_ARGS(&root)) == S_OK);

    D3D12_INPUT_ELEMENT_DESC layout[2] = {{"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,
                                           D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
                                          {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 12,
                                           D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0}};
    D3D12_GRAPHICS_PIPELINE_STATE_DESC good{};
    good.pRootSignature = root;
    good.VS = {kTriangleVS, kTriangleVSSize};
    good.PS = {kTrianglePS, kTrianglePSSize};
    good.InputLayout = {layout, 2};
    good.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    good.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    good.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    good.SampleMask = UINT_MAX;
    good.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    good.NumRenderTargets = 1;
    good.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
    good.SampleDesc.Count = 1;
    ID3D12PipelineState* pso = nullptr;
    CHECK(device->CreateGraphicsPipelineState(&good, IID_PPV_ARGS(&pso)) == S_OK);
    CHECK(pso->Release() == 0);

    auto expect_rejected = [&](D3D12_GRAPHICS_PIPELINE_STATE_DESC desc) {
        ID3D12PipelineState* rejected = nullptr;
        CHECK(FAILED(device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&rejected))));
        CHECK(rejected == nullptr);
    };
    D3D12_GRAPHICS_PIPELINE_STATE_DESC bad = good;
    poison(bad.RasterizerState.CullMode);
    expect_rejected(bad);
    bad = good;
    poison(bad.RasterizerState.FillMode);
    expect_rejected(bad);
    bad = good;
    poison(bad.RTVFormats[0]);
    expect_rejected(bad);
    bad = good;
    poison(bad.PrimitiveTopologyType);
    expect_rejected(bad);
    D3D12_INPUT_ELEMENT_DESC bad_layout[2] = {layout[0], layout[1]};
    bad = good;
    bad.InputLayout = {bad_layout, 2};
    poison(bad_layout[1].Format);
    expect_rejected(bad);
    bad_layout[1] = layout[1];
    poison(bad_layout[1].InputSlotClass);
    expect_rejected(bad);

    IDXGIFactory4* factory = nullptr;
    CHECK(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)) == S_OK);
    CHECK(device->CreateCommandQueue(
              [] {
                  static D3D12_COMMAND_QUEUE_DESC d{};
                  return &d;
              }(),
              IID_PPV_ARGS(&queue)) == S_OK);
    DXGI_SWAP_CHAIN_DESC1 sc{};
    sc.Width = 8;
    sc.Height = 8;
    sc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sc.SampleDesc.Count = 1;
    sc.BufferCount = 2;
    sc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    IDXGISwapChain1* chain = nullptr;
    poison(sc.Format);
    CHECK(factory->CreateSwapChainForHwnd(queue, 4, &sc, nullptr, nullptr, &chain) ==
          DXGI_ERROR_INVALID_CALL);
    sc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    poison(sc.SwapEffect);
    CHECK(factory->CreateSwapChainForHwnd(queue, 4, &sc, nullptr, nullptr, &chain) ==
          DXGI_ERROR_INVALID_CALL);
    CHECK(chain == nullptr);

    CHECK(factory->Release() == 0);
    CHECK(queue->Release() == 0);
    CHECK(root->Release() == 0);
    CHECK(blob->Release() == 0);
    CHECK(device->Release() == 0);
}
